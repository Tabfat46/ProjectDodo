#include "vk_webgpu_driver.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <string>
#include <type_traits>
#include <vector>

#include "vk_webgpu_protocol.h"
#include "wasm_guest_memory.h"

namespace nx::vk_webgpu {

namespace {
struct DeviceMemory {
    VkDeviceSize size = 0;
    VkMemoryPropertyFlags properties = 0;
    uint64_t guest_address = 0;
    VkDeviceSize mapped_offset = 0;
    VkDeviceSize mapped_size = 0;
    bool mapped = false;
};

struct Buffer {
    uint32_t id = 0;
    VkDeviceSize size = 0;
    VkBufferUsageFlags usage = 0;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize memory_offset = 0;
    std::vector<uint8_t> last_upload;
};

struct Image {
    uint32_t id = 0;
    VkImageType type = VK_IMAGE_TYPE_2D;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent3D extent{};
    uint32_t mip_levels = 1;
    uint32_t array_layers = 1;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkImageTiling tiling = VK_IMAGE_TILING_OPTIMAL;
    VkImageUsageFlags usage = 0;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize memory_offset = 0;
};

struct ImageView { uint32_t id = 0; VkImage image = VK_NULL_HANDLE; };
struct Sampler { uint32_t id = 0; };
struct ShaderModule { uint32_t id = 0; };

std::mutex g_driver_mutex;
std::vector<Buffer*> g_buffers;
std::vector<Image*> g_images;
std::vector<ImageView*> g_image_views;
std::vector<Sampler*> g_samplers;
std::vector<ShaderModule*> g_shader_modules;
std::atomic<uint32_t> g_next_object_id{1};
std::atomic<bool> g_device_lost{false};

template <typename Handle, typename Object>
Handle make_handle(Object* object) {
    if constexpr (std::is_pointer_v<Handle>) return reinterpret_cast<Handle>(object);
    else return static_cast<Handle>(reinterpret_cast<uintptr_t>(object));
}

template <typename Object, typename Handle>
Object* get_object(Handle handle) {
    if constexpr (std::is_pointer_v<Handle>) return reinterpret_cast<Object*>(handle);
    else return reinterpret_cast<Object*>(static_cast<uintptr_t>(handle));
}

DeviceMemory* get_memory(VkDeviceMemory handle) { return get_object<DeviceMemory>(handle); }
Buffer* get_buffer(VkBuffer handle) { return get_object<Buffer>(handle); }
Image* get_image(VkImage handle) { return get_object<Image>(handle); }
ImageView* get_image_view(VkImageView handle) { return get_object<ImageView>(handle); }
Sampler* get_sampler(VkSampler handle) { return get_object<Sampler>(handle); }
ShaderModule* get_shader_module(VkShaderModule handle) { return get_object<ShaderModule>(handle); }

bool range_valid(const DeviceMemory* memory, VkDeviceSize offset, VkDeviceSize size) {
    if (!memory || offset > memory->size) return false;
    if (size == VK_WHOLE_SIZE) size = memory->size - offset;
    return size && size <= memory->size - offset;
}

bool mapped_range_valid(const DeviceMemory* memory, VkDeviceSize offset, VkDeviceSize size) {
    if (!memory || !memory->mapped || !range_valid(memory, offset, size)) return false;
    if (size == VK_WHOLE_SIZE) size = memory->size - offset;
    return offset >= memory->mapped_offset && offset - memory->mapped_offset <= memory->mapped_size &&
           size <= memory->mapped_size - (offset - memory->mapped_offset);
}

uint64_t align_up(uint64_t value, uint64_t alignment) {
    if (!alignment || value > std::numeric_limits<uint64_t>::max() - (alignment - 1)) return 0;
    return (value + alignment - 1) & ~(alignment - 1);
}

bool flush_mapped_buffers_locked() {
    if (g_device_lost.load(std::memory_order_relaxed)) return false;
    std::vector<DeviceMemory*> clear_memories;
    for (Buffer* buffer : g_buffers) {
        DeviceMemory* memory = get_memory(buffer->memory);
        if (!memory || !memory->guest_address || !memory->mapped || !buffer->size ||
            buffer->memory_offset > memory->size || buffer->size > memory->size - buffer->memory_offset ||
            buffer->memory_offset < memory->mapped_offset) continue;
        const VkDeviceSize relative = buffer->memory_offset - memory->mapped_offset;
        if (relative > memory->mapped_size || buffer->size > memory->mapped_size - relative ||
            buffer->size > std::numeric_limits<size_t>::max() - 3) continue;
        const uint64_t address = memory->guest_address + buffer->memory_offset;
        const size_t size = static_cast<size_t>(buffer->size);
        if (!wasm::guest_memory_range_dirty(address, size)) continue;

        const size_t padded_size = (size + 3u) & ~size_t(3u);
        std::vector<uint8_t> data(padded_size, 0);
        if (!wasm::read_guest_memory(address, data.data(), size)) continue;
        const bool changed = buffer->last_upload.size() != data.size() ||
            std::memcmp(buffer->last_upload.data(), data.data(), data.size()) != 0;
        if (changed) {
            const std::string message = "{\"op\":\"writeBuffer\",\"buffer\":" +
                std::to_string(buffer->id) + ",\"offset\":0}";
            try {
                send_oneway(message, data.data(), data.size());
            } catch (...) {
                g_device_lost.store(true, std::memory_order_relaxed);
                return false;
            }
            buffer->last_upload = std::move(data);
        }
        if (std::find(clear_memories.begin(), clear_memories.end(), memory) == clear_memories.end())
            clear_memories.push_back(memory);
    }
    // Clear only after every buffer sharing an allocation has been inspected.
    for (DeviceMemory* memory : clear_memories) {
        wasm::clear_guest_memory_dirty(memory->guest_address + memory->mapped_offset,
                                       static_cast<size_t>(memory->mapped_size));
    }
    return true;
}
}  // namespace

void flush_mapped_buffers() {
    std::lock_guard lock(g_driver_mutex);
    (void)flush_mapped_buffers_locked();
}

VkResult allocate_device_memory(const VkMemoryAllocateInfo* info, VkDeviceMemory* output) {
    if (!info || !output || !info->allocationSize) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (info->memoryTypeIndex > 1) return VK_ERROR_FEATURE_NOT_PRESENT;
    auto* memory = new (std::nothrow) DeviceMemory;
    if (!memory) return VK_ERROR_OUT_OF_HOST_MEMORY;
    memory->size = info->allocationSize;
    memory->properties = info->memoryTypeIndex == 1
        ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT
        : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if (memory->properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        if (!wasm::allocate_guest_memory_address(memory->size, 0x1000, memory->guest_address)) {
            delete memory;
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    *output = make_handle<VkDeviceMemory>(memory);
    return VK_SUCCESS;
}

void free_device_memory(VkDeviceMemory handle) {
    DeviceMemory* memory = get_memory(handle);
    if (!memory) return;
    flush_mapped_buffers();
    {
        std::lock_guard lock(g_driver_mutex);
        for (Buffer* buffer : g_buffers) {
            if (buffer->memory == handle) {
                buffer->memory = VK_NULL_HANDLE;
                buffer->memory_offset = 0;
                buffer->last_upload.clear();
            }
        }
        memory->mapped = false;
    }
    if (memory->guest_address) wasm::release_guest_memory_address(memory->guest_address);
    delete memory;
}

VkResult map_guest_memory(VkDeviceMemory handle, VkDeviceSize offset, VkDeviceSize size, uint64_t* guest_address) {
    if (!guest_address) return VK_ERROR_MEMORY_MAP_FAILED;
    std::lock_guard lock(g_driver_mutex);
    DeviceMemory* memory = get_memory(handle);
    if (!memory || !(memory->properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ||
        memory->mapped || !range_valid(memory, offset, size)) return VK_ERROR_MEMORY_MAP_FAILED;
    if (size == VK_WHOLE_SIZE) size = memory->size - offset;
    memory->mapped = true;
    memory->mapped_offset = offset;
    memory->mapped_size = size;
    *guest_address = memory->guest_address + offset;
    return VK_SUCCESS;
}

void unmap_guest_memory(VkDeviceMemory handle) {
    flush_mapped_buffers();
    std::lock_guard lock(g_driver_mutex);
    if (DeviceMemory* memory = get_memory(handle)) {
        memory->mapped = false;
        memory->mapped_offset = 0;
        memory->mapped_size = 0;
    }
}

VkResult flush_guest_memory_ranges(uint32_t count, const VkMappedMemoryRange* ranges) {
    if (count && !ranges) return VK_ERROR_MEMORY_MAP_FAILED;
    {
        std::lock_guard lock(g_driver_mutex);
        for (uint32_t i = 0; i < count; ++i) {
            DeviceMemory* memory = get_memory(ranges[i].memory);
            if (!mapped_range_valid(memory, ranges[i].offset, ranges[i].size))
                return VK_ERROR_MEMORY_MAP_FAILED;
        }
        if (!flush_mapped_buffers_locked()) return VK_ERROR_DEVICE_LOST;
    }
    return VK_SUCCESS;
}

VkResult invalidate_guest_memory_ranges(uint32_t count, const VkMappedMemoryRange* ranges) {
    if (count && !ranges) return VK_ERROR_MEMORY_MAP_FAILED;
    std::lock_guard lock(g_driver_mutex);
    for (uint32_t i = 0; i < count; ++i) {
        DeviceMemory* memory = get_memory(ranges[i].memory);
        if (!memory || !memory->mapped || !range_valid(memory, ranges[i].offset, ranges[i].size))
            return VK_ERROR_MEMORY_MAP_FAILED;
    }
    // All exposed memory types are host-coherent; the WebGPU queue readback path updates guest pages before invalidation.
    return VK_SUCCESS;
}

void get_device_memory_commitment(VkDeviceMemory handle, VkDeviceSize* committed) {
    if (!committed) return;
    std::lock_guard lock(g_driver_mutex);
    DeviceMemory* memory = get_memory(handle);
    *committed = memory ? memory->size : 0;
}

uint64_t device_memory_guest_address(VkDeviceMemory handle) {
    std::lock_guard lock(g_driver_mutex);
    DeviceMemory* memory = get_memory(handle);
    return memory ? memory->guest_address : 0;
}

VkDeviceSize device_memory_size(VkDeviceMemory handle) {
    std::lock_guard lock(g_driver_mutex);
    DeviceMemory* memory = get_memory(handle);
    return memory ? memory->size : 0;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice, const VkBufferCreateInfo* info,
                                               const VkAllocationCallbacks*, VkBuffer* output) {
    if (!info || !output || !info->size || info->flags) return VK_ERROR_INITIALIZATION_FAILED;
    auto* buffer = new (std::nothrow) Buffer;
    if (!buffer) return VK_ERROR_OUT_OF_HOST_MEMORY;
    buffer->id = g_next_object_id.fetch_add(1, std::memory_order_relaxed);
    buffer->size = info->size;
    buffer->usage = info->usage;
    const std::string message = "{\"op\":\"vkCreateBuffer\",\"id\":" + std::to_string(buffer->id) +
        ",\"size\":" + std::to_string(buffer->size) + ",\"usage\":" + std::to_string(buffer->usage) + "}";
    try {
        send_oneway(message);
    } catch (...) {
        delete buffer;
        return VK_ERROR_DEVICE_LOST;
    }
    {
        std::lock_guard lock(g_driver_mutex);
        g_buffers.push_back(buffer);
    }
    *output = make_handle<VkBuffer>(buffer);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice, VkBuffer handle, const VkAllocationCallbacks*) {
    Buffer* buffer = get_buffer(handle);
    if (!buffer) return;
    {
        std::lock_guard lock(g_driver_mutex);
        g_buffers.erase(std::remove(g_buffers.begin(), g_buffers.end(), buffer), g_buffers.end());
    }
    try {
        send_oneway("{\"op\":\"destroy\",\"ids\":[" + std::to_string(buffer->id) + "]}");
    } catch (...) {
        g_device_lost.store(true, std::memory_order_relaxed);
    }
    delete buffer;
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice, VkBuffer handle, VkMemoryRequirements* requirements) {
    Buffer* buffer = get_buffer(handle);
    if (!buffer || !requirements) return;
    requirements->size = align_up(buffer->size, 256);
    requirements->alignment = 256;
    requirements->memoryTypeBits = 0x3;
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements2(VkDevice device,
    const VkBufferMemoryRequirementsInfo2* info, VkMemoryRequirements2* requirements) {
    if (!info || !requirements) return;
    vkGetBufferMemoryRequirements(device, info->buffer, &requirements->memoryRequirements);
    for (auto* next = static_cast<VkBaseOutStructure*>(requirements->pNext); next; next = next->pNext) {
        if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS) {
            auto* dedicated = reinterpret_cast<VkMemoryDedicatedRequirements*>(next);
            dedicated->prefersDedicatedAllocation = VK_FALSE;
            dedicated->requiresDedicatedAllocation = VK_FALSE;
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements2KHR(VkDevice device,
    const VkBufferMemoryRequirementsInfo2* info, VkMemoryRequirements2* requirements) {
    vkGetBufferMemoryRequirements2(device, info, requirements);
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice, VkBuffer buffer_handle,
                                                   VkDeviceMemory memory_handle, VkDeviceSize offset) {
    Buffer* buffer = get_buffer(buffer_handle);
    DeviceMemory* memory = get_memory(memory_handle);
    if (!buffer || !memory || (offset & 255u) || offset > memory->size || buffer->size > memory->size - offset)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    std::lock_guard lock(g_driver_mutex);
    buffer->memory = memory_handle;
    buffer->memory_offset = offset;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory2(VkDevice device, uint32_t count,
                                                    const VkBindBufferMemoryInfo* infos) {
    if (count && !infos) return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0; i < count; ++i) {
        const VkResult result = nx::vk_webgpu::vkBindBufferMemory(device, infos[i].buffer, infos[i].memory, infos[i].memoryOffset);
        if (result != VK_SUCCESS) return result;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory2KHR(VkDevice device, uint32_t count,
                                                       const VkBindBufferMemoryInfo* infos) {
    return nx::vk_webgpu::vkBindBufferMemory2(device, count, infos);
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice, const VkMemoryAllocateInfo* info,
                                                 const VkAllocationCallbacks*, VkDeviceMemory* memory) {
    return allocate_device_memory(info, memory);
}

VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks*) {
    free_device_memory(memory);
}

VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(VkDevice, VkDeviceMemory memory, VkDeviceSize offset,
                                            VkDeviceSize size, VkMemoryMapFlags, void** data) {
    if (!data) return VK_ERROR_MEMORY_MAP_FAILED;
    uint64_t address = 0;
    VkResult result = map_guest_memory(memory, offset, size, &address);
    if (result != VK_SUCCESS) return result;
    const VkDeviceSize length = size == VK_WHOLE_SIZE ? device_memory_size(memory) - offset : size;
    *data = wasm::guest_memory_pointer(address, static_cast<size_t>(length));
    if (!*data) {
        unmap_guest_memory(memory);
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkUnmapMemory(VkDevice, VkDeviceMemory memory) {
    unmap_guest_memory(memory);
}

VKAPI_ATTR VkResult VKAPI_CALL vkFlushMappedMemoryRanges(VkDevice, uint32_t count,
                                                          const VkMappedMemoryRange* ranges) {
    return flush_guest_memory_ranges(count, ranges);
}

VKAPI_ATTR VkResult VKAPI_CALL vkInvalidateMappedMemoryRanges(VkDevice, uint32_t count,
                                                               const VkMappedMemoryRange* ranges) {
    return invalidate_guest_memory_ranges(count, ranges);
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceMemoryCommitment(VkDevice, VkDeviceMemory memory, VkDeviceSize* committed) {
    get_device_memory_commitment(memory, committed);
}

VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory2(VkDevice, const VkMemoryMapInfo* info, void** data) {
    if (!info || !data) return VK_ERROR_MEMORY_MAP_FAILED;
    uint64_t address = 0;
    VkResult result = map_guest_memory(info->memory, info->offset, info->size, &address);
    if (result != VK_SUCCESS) return result;
    const VkDeviceSize length = info->size == VK_WHOLE_SIZE ? device_memory_size(info->memory) - info->offset : info->size;
    *data = wasm::guest_memory_pointer(address, static_cast<size_t>(length));
    if (!*data) {
        unmap_guest_memory(info->memory);
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory2KHR(VkDevice device, const VkMemoryMapInfo* info, void** data) {
    return nx::vk_webgpu::vkMapMemory2(device, info, data);
}

VKAPI_ATTR VkResult VKAPI_CALL vkUnmapMemory2(VkDevice, const VkMemoryUnmapInfo* info) {
    if (!info) return VK_ERROR_MEMORY_MAP_FAILED;
    unmap_guest_memory(info->memory);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkUnmapMemory2KHR(VkDevice device, const VkMemoryUnmapInfo* info) {
    return nx::vk_webgpu::vkUnmapMemory2(device, info);
}

}  // namespace nx::vk_webgpu
