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
#include "platform.h"
#include "wasm_guest_memory.h"

namespace nx::vk_webgpu {

namespace {
struct PhysicalDevice;
struct Instance { PhysicalDevice* physical = nullptr; };
struct PhysicalDevice { Instance* instance = nullptr; };
struct Queue;
struct Device { PhysicalDevice* physical = nullptr; Queue* queue = nullptr; };
struct Queue { Device* device = nullptr; };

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
struct Swapchain {
    std::vector<VkImage> images;
    uint32_t next_image = 0;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_UNDEFINED;
};

struct Sampler { uint32_t id = 0; };
struct ShaderModule { uint32_t id = 0; };

std::mutex g_driver_mutex;
std::vector<Instance*> g_instances;
std::vector<PhysicalDevice*> g_physical_devices;
std::vector<Device*> g_devices;
std::vector<Queue*> g_queues;
std::vector<Buffer*> g_buffers;
std::vector<Image*> g_images;
std::vector<ImageView*> g_image_views;
std::vector<Swapchain*> g_swapchains;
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

Instance* get_instance(VkInstance handle) { return get_object<Instance>(handle); }
PhysicalDevice* get_physical_device(VkPhysicalDevice handle) { return get_object<PhysicalDevice>(handle); }
Device* get_device(VkDevice handle) { return get_object<Device>(handle); }
Queue* get_queue(VkQueue handle) { return get_object<Queue>(handle); }
DeviceMemory* get_memory(VkDeviceMemory handle) { return get_object<DeviceMemory>(handle); }
Buffer* get_buffer(VkBuffer handle) { return get_object<Buffer>(handle); }
Image* get_image(VkImage handle) { return get_object<Image>(handle); }
ImageView* get_image_view(VkImageView handle) { return get_object<ImageView>(handle); }
Swapchain* get_swapchain(VkSwapchainKHR handle) { return get_object<Swapchain>(handle); }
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

struct FormatBlock { uint32_t width; uint32_t height; uint32_t bytes; };

FormatBlock format_block(VkFormat format) {
    const int32_t f = static_cast<int32_t>(format);
    if (f >= 157 && f <= 184) {
        static constexpr uint8_t dimensions[][2] = {
            {4,4}, {5,4}, {5,5}, {6,5}, {6,6}, {8,5}, {8,6},
            {8,8}, {10,5}, {10,6}, {10,8}, {10,10}, {12,10}, {12,12},
        };
        const auto& d = dimensions[static_cast<size_t>((f - 157) / 2)];
        return {d[0], d[1], 16};
    }
    if ((f >= 131 && f <= 146) || (f >= 147 && f <= 154)) return {4, 4, 16};
    if (f >= 9 && f <= 14) return {1, 1, 1};
    if (f >= 16 && f <= 21) return {1, 1, 2};
    if ((f >= 23 && f <= 28) || (f >= 30 && f <= 35)) return {1, 1, 3};
    if ((f >= 37 && f <= 42) || (f >= 44 && f <= 49) || (f >= 51 && f <= 63)) return {1, 1, 4};
    if (f >= 70 && f <= 76) return {1, 1, 2};
    if (f >= 77 && f <= 83) return {1, 1, 4};
    if (f >= 84 && f <= 90) return {1, 1, 6};
    if (f >= 91 && f <= 97) return {1, 1, 8};
    if (f >= 98 && f <= 100) return {1, 1, 4};
    if (f >= 101 && f <= 103) return {1, 1, 8};
    if (f >= 104 && f <= 106) return {1, 1, 12};
    if (f >= 107 && f <= 109) return {1, 1, 16};
    if (f >= 110 && f <= 112) return {1, 1, 8};
    if (f >= 113 && f <= 115) return {1, 1, 16};
    if (f >= 116 && f <= 118) return {1, 1, 24};
    if (f >= 119 && f <= 121) return {1, 1, 32};
    if (f == 124 || f == 125) return {1, 1, 2};
    if (f == 126 || f == 127) return {1, 1, 4};
    if (f == 128 || f == 129) return {1, 1, 4};
    if (f == 130) return {1, 1, 8};
    return {1, 1, 4};
}

VkDeviceSize image_memory_size(const Image* image) {
    if (!image) return 0;
    const FormatBlock block = format_block(image->format);
    uint64_t total = 0;
    const uint32_t mips = std::max(1u, image->mip_levels);
    const uint32_t layers = std::max(1u, image->array_layers);
    const uint32_t samples = std::max(1u, static_cast<uint32_t>(image->samples));
    for (uint32_t mip = 0; mip < mips; ++mip) {
        const uint64_t width = std::max(1u, image->extent.width >> std::min(mip, 31u));
        const uint64_t height = std::max(1u, image->extent.height >> std::min(mip, 31u));
        const uint64_t depth = image->type == VK_IMAGE_TYPE_3D
            ? std::max(1u, image->extent.depth >> std::min(mip, 31u)) : 1;
        const uint64_t bx = (width + block.width - 1) / block.width;
        const uint64_t by = (height + block.height - 1) / block.height;
        if (bx && by > std::numeric_limits<uint64_t>::max() / bx) return std::numeric_limits<uint64_t>::max();
        uint64_t level = bx * by;
        if (depth && level > std::numeric_limits<uint64_t>::max() / depth) return std::numeric_limits<uint64_t>::max();
        level *= depth;
        if (block.bytes && level > std::numeric_limits<uint64_t>::max() / block.bytes) return std::numeric_limits<uint64_t>::max();
        level *= block.bytes;
        if (layers && level > std::numeric_limits<uint64_t>::max() / layers) return std::numeric_limits<uint64_t>::max();
        level *= layers;
        if (samples && level > std::numeric_limits<uint64_t>::max() / samples) return std::numeric_limits<uint64_t>::max();
        level *= samples;
        if (total > std::numeric_limits<uint64_t>::max() - level) return std::numeric_limits<uint64_t>::max();
        total += level;
    }
    return align_up(std::max<uint64_t>(total, 1), 256);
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
        for (Image* image : g_images) {
            if (image->memory == handle) {
                image->memory = VK_NULL_HANDLE;
                image->memory_offset = 0;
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
    nx::vk_webgpu::vkGetBufferMemoryRequirements(device, info->buffer, &requirements->memoryRequirements);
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
    nx::vk_webgpu::vkGetBufferMemoryRequirements2(device, info, requirements);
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

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice, const VkImageCreateInfo* info,
                                               const VkAllocationCallbacks*, VkImage* output) {
    if (!info || !output || !info->extent.width || !info->extent.height || !info->extent.depth ||
        !info->mipLevels || !info->arrayLayers) return VK_ERROR_INITIALIZATION_FAILED;
    if (info->flags & (VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
                       VK_IMAGE_CREATE_SPARSE_ALIASED_BIT)) return VK_ERROR_FEATURE_NOT_PRESENT;
    auto* image = new (std::nothrow) Image;
    if (!image) return VK_ERROR_OUT_OF_HOST_MEMORY;
    image->id = g_next_object_id.fetch_add(1, std::memory_order_relaxed);
    image->type = info->imageType;
    image->format = info->format;
    image->extent = info->extent;
    image->mip_levels = info->mipLevels;
    image->array_layers = info->arrayLayers;
    image->samples = info->samples;
    image->tiling = info->tiling;
    image->usage = info->usage;
    const std::string message = "{\"op\":\"vkCreateImage\",\"id\":" + std::to_string(image->id) +
        ",\"format\":" + std::to_string(static_cast<int32_t>(info->format)) +
        ",\"tiling\":" + std::to_string(static_cast<int32_t>(info->tiling)) +
        ",\"extent\":{\"width\":" + std::to_string(info->extent.width) +
        ",\"height\":" + std::to_string(info->extent.height) +
        ",\"depth\":" + std::to_string(info->extent.depth) + "}" +
        ",\"imageType\":" + std::to_string(static_cast<int32_t>(info->imageType)) +
        ",\"mipLevels\":" + std::to_string(info->mipLevels) +
        ",\"arrayLayers\":" + std::to_string(info->arrayLayers) +
        ",\"samples\":" + std::to_string(static_cast<uint32_t>(info->samples)) +
        ",\"usage\":" + std::to_string(info->usage) + "}";
    try {
        send_oneway(message);
    } catch (...) {
        delete image;
        return VK_ERROR_DEVICE_LOST;
    }
    {
        std::lock_guard lock(g_driver_mutex);
        g_images.push_back(image);
    }
    *output = make_handle<VkImage>(image);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice, VkImage handle, const VkAllocationCallbacks*) {
    Image* image = get_image(handle);
    if (!image) return;
    {
        std::lock_guard lock(g_driver_mutex);
        g_images.erase(std::remove(g_images.begin(), g_images.end(), image), g_images.end());
    }
    try { send_oneway("{\"op\":\"destroy\",\"ids\":[" + std::to_string(image->id) + "]}"); }
    catch (...) { g_device_lost.store(true, std::memory_order_relaxed); }
    delete image;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice, const VkImageViewCreateInfo* info,
                                                   const VkAllocationCallbacks*, VkImageView* output) {
    if (!info || !output) return VK_ERROR_INITIALIZATION_FAILED;
    Image* image = get_image(info->image);
    if (!image) return VK_ERROR_INITIALIZATION_FAILED;
    auto* view = new (std::nothrow) ImageView;
    if (!view) return VK_ERROR_OUT_OF_HOST_MEMORY;
    view->id = g_next_object_id.fetch_add(1, std::memory_order_relaxed);
    view->image = info->image;
    const auto& sw = info->components;
    const auto& r = info->subresourceRange;
    const std::string message = "{\"op\":\"vkCreateImageView\",\"id\":" + std::to_string(view->id) +
        ",\"image\":" + std::to_string(image->id) +
        ",\"viewType\":" + std::to_string(static_cast<int32_t>(info->viewType)) +
        ",\"format\":" + std::to_string(static_cast<int32_t>(info->format)) +
        ",\"components\":{\"r\":" + std::to_string(static_cast<int32_t>(sw.r)) +
        ",\"g\":" + std::to_string(static_cast<int32_t>(sw.g)) +
        ",\"b\":" + std::to_string(static_cast<int32_t>(sw.b)) +
        ",\"a\":" + std::to_string(static_cast<int32_t>(sw.a)) + "}" +
        ",\"subresourceRange\":{\"aspectMask\":" + std::to_string(r.aspectMask) +
        ",\"baseMipLevel\":" + std::to_string(r.baseMipLevel) +
        ",\"levelCount\":" + std::to_string(r.levelCount) +
        ",\"baseArrayLayer\":" + std::to_string(r.baseArrayLayer) +
        ",\"layerCount\":" + std::to_string(r.layerCount) + "}}";
    try { send_oneway(message); }
    catch (...) { delete view; return VK_ERROR_DEVICE_LOST; }
    {
        std::lock_guard lock(g_driver_mutex);
        g_image_views.push_back(view);
    }
    *output = make_handle<VkImageView>(view);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice, VkImageView handle, const VkAllocationCallbacks*) {
    ImageView* view = get_image_view(handle);
    if (!view) return;
    {
        std::lock_guard lock(g_driver_mutex);
        g_image_views.erase(std::remove(g_image_views.begin(), g_image_views.end(), view), g_image_views.end());
    }
    try { send_oneway("{\"op\":\"destroy\",\"ids\":[" + std::to_string(view->id) + "]}"); }
    catch (...) { g_device_lost.store(true, std::memory_order_relaxed); }
    delete view;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(VkDevice, const VkSamplerCreateInfo* info,
                                                 const VkAllocationCallbacks*, VkSampler* output) {
    if (!info || !output) return VK_ERROR_INITIALIZATION_FAILED;
    auto* sampler = new (std::nothrow) Sampler;
    if (!sampler) return VK_ERROR_OUT_OF_HOST_MEMORY;
    sampler->id = g_next_object_id.fetch_add(1, std::memory_order_relaxed);
    const std::string message = "{\"op\":\"vkCreateSampler\",\"id\":" + std::to_string(sampler->id) +
        ",\"magFilter\":" + std::to_string(static_cast<int32_t>(info->magFilter)) +
        ",\"minFilter\":" + std::to_string(static_cast<int32_t>(info->minFilter)) +
        ",\"mipmapMode\":" + std::to_string(static_cast<int32_t>(info->mipmapMode)) +
        ",\"addressModeU\":" + std::to_string(static_cast<int32_t>(info->addressModeU)) +
        ",\"addressModeV\":" + std::to_string(static_cast<int32_t>(info->addressModeV)) +
        ",\"addressModeW\":" + std::to_string(static_cast<int32_t>(info->addressModeW)) +
        ",\"mipLodBias\":" + std::to_string(info->mipLodBias) +
        ",\"anisotropyEnable\":" + std::to_string(info->anisotropyEnable) +
        ",\"maxAnisotropy\":" + std::to_string(info->maxAnisotropy) +
        ",\"compareEnable\":" + std::to_string(info->compareEnable) +
        ",\"compareOp\":" + std::to_string(static_cast<int32_t>(info->compareOp)) +
        ",\"minLod\":" + std::to_string(info->minLod) +
        ",\"maxLod\":" + std::to_string(info->maxLod) +
        ",\"borderColor\":" + std::to_string(static_cast<int32_t>(info->borderColor)) +
        ",\"unnormalizedCoordinates\":" + std::to_string(info->unnormalizedCoordinates) + "}";
    try { send_oneway(message); }
    catch (...) { delete sampler; return VK_ERROR_DEVICE_LOST; }
    {
        std::lock_guard lock(g_driver_mutex);
        g_samplers.push_back(sampler);
    }
    *output = make_handle<VkSampler>(sampler);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySampler(VkDevice, VkSampler handle, const VkAllocationCallbacks*) {
    Sampler* sampler = get_sampler(handle);
    if (!sampler) return;
    {
        std::lock_guard lock(g_driver_mutex);
        g_samplers.erase(std::remove(g_samplers.begin(), g_samplers.end(), sampler), g_samplers.end());
    }
    try { send_oneway("{\"op\":\"destroy\",\"ids\":[" + std::to_string(sampler->id) + "]}"); }
    catch (...) { g_device_lost.store(true, std::memory_order_relaxed); }
    delete sampler;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(VkDevice, const VkShaderModuleCreateInfo* info,
                                                      const VkAllocationCallbacks*, VkShaderModule* output) {
    if (!info || !output || !info->pCode || !info->codeSize || (info->codeSize & 3u))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto* shader = new (std::nothrow) ShaderModule;
    if (!shader) return VK_ERROR_OUT_OF_HOST_MEMORY;
    shader->id = g_next_object_id.fetch_add(1, std::memory_order_relaxed);
    try {
        send_oneway("{\"op\":\"vkCreateShaderModule\",\"id\":" + std::to_string(shader->id) + "}",
                    reinterpret_cast<const uint8_t*>(info->pCode), info->codeSize);
    } catch (...) {
        delete shader;
        return VK_ERROR_DEVICE_LOST;
    }
    {
        std::lock_guard lock(g_driver_mutex);
        g_shader_modules.push_back(shader);
    }
    *output = make_handle<VkShaderModule>(shader);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice, VkShaderModule handle, const VkAllocationCallbacks*) {
    ShaderModule* shader = get_shader_module(handle);
    if (!shader) return;
    {
        std::lock_guard lock(g_driver_mutex);
        g_shader_modules.erase(std::remove(g_shader_modules.begin(), g_shader_modules.end(), shader), g_shader_modules.end());
    }
    try { send_oneway("{\"op\":\"destroy\",\"ids\":[" + std::to_string(shader->id) + "]}"); }
    catch (...) { g_device_lost.store(true, std::memory_order_relaxed); }
    delete shader;
}

VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(VkDevice, VkImage handle, VkMemoryRequirements* requirements) {
    Image* image = get_image(handle);
    if (!image || !requirements) return;
    requirements->size = image_memory_size(image);
    requirements->alignment = 256;
    requirements->memoryTypeBits = 0x3;
}

VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements2(VkDevice device,
    const VkImageMemoryRequirementsInfo2* info, VkMemoryRequirements2* requirements) {
    if (!info || !requirements) return;
    nx::vk_webgpu::vkGetImageMemoryRequirements(device, info->image, &requirements->memoryRequirements);
    for (auto* next = static_cast<VkBaseOutStructure*>(requirements->pNext); next; next = next->pNext) {
        if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS) {
            auto* dedicated = reinterpret_cast<VkMemoryDedicatedRequirements*>(next);
            dedicated->prefersDedicatedAllocation = VK_FALSE;
            dedicated->requiresDedicatedAllocation = VK_FALSE;
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements2KHR(VkDevice device,
    const VkImageMemoryRequirementsInfo2* info, VkMemoryRequirements2* requirements) {
    nx::vk_webgpu::vkGetImageMemoryRequirements2(device, info, requirements);
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice, VkImage handle, VkDeviceMemory memory_handle,
                                                  VkDeviceSize offset) {
    Image* image = get_image(handle);
    DeviceMemory* memory = get_memory(memory_handle);
    const VkDeviceSize size = image_memory_size(image);
    if (!image || !memory || (offset & 255u) || offset > memory->size || size > memory->size - offset)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    std::lock_guard lock(g_driver_mutex);
    image->memory = memory_handle;
    image->memory_offset = offset;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory2(VkDevice device, uint32_t count,
                                                   const VkBindImageMemoryInfo* infos) {
    if (count && !infos) return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0; i < count; ++i) {
        const VkResult result = nx::vk_webgpu::vkBindImageMemory(device, infos[i].image, infos[i].memory, infos[i].memoryOffset);
        if (result != VK_SUCCESS) return result;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory2KHR(VkDevice device, uint32_t count,
                                                      const VkBindImageMemoryInfo* infos) {
    return nx::vk_webgpu::vkBindImageMemory2(device, count, infos);
}

namespace {
template <typename T, size_t N>
VkResult enumerate_host(const T (&available)[N], uint32_t* count, T* output) {
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    if (!output) {
        *count = static_cast<uint32_t>(N);
        return VK_SUCCESS;
    }
    const uint32_t written = std::min(*count, static_cast<uint32_t>(N));
    std::copy_n(std::begin(available), written, output);
    *count = written;
    return written < N ? VK_INCOMPLETE : VK_SUCCESS;
}

VkQueueFamilyProperties web_queue_family_properties() {
    VkQueueFamilyProperties properties{};
    properties.queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
    properties.queueCount = 1;
    properties.timestampValidBits = 64;
    properties.minImageTransferGranularity = {1, 1, 1};
    return properties;
}

void fill_web_features(VkPhysicalDeviceFeatures& f) {
    std::memset(&f, 0, sizeof(f));
    f.robustBufferAccess = VK_TRUE;
    f.fullDrawIndexUint32 = VK_TRUE;
    f.imageCubeArray = VK_TRUE;
    f.independentBlend = VK_TRUE;
    f.multiDrawIndirect = VK_TRUE;
    f.drawIndirectFirstInstance = VK_TRUE;
    f.depthClamp = VK_TRUE;
    f.depthBiasClamp = VK_TRUE;
    f.samplerAnisotropy = VK_TRUE;
}

void fill_web_memory_properties(VkPhysicalDeviceMemoryProperties& p) {
    std::memset(&p, 0, sizeof(p));
    p.memoryTypeCount = 2;
    p.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    p.memoryTypes[0].heapIndex = 0;
    p.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    p.memoryTypes[1].heapIndex = 0;
    p.memoryHeapCount = 1;
    p.memoryHeaps[0].size = 2ull * 1024 * 1024 * 1024;
    p.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
}

void fill_web_properties(VkPhysicalDeviceProperties& p) {
    std::memset(&p, 0, sizeof(p));
    p.apiVersion = VK_API_VERSION_1_1;
    p.driverVersion = 1;
    p.vendorID = 0x1AE0;
    p.deviceID = 1;
    p.deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    std::strncpy(p.deviceName, "Project Dodo WebGPU", sizeof(p.deviceName) - 1);
    auto& l = p.limits;
    l.maxImageDimension1D = 8192;
    l.maxImageDimension2D = 8192;
    l.maxImageDimension3D = 2048;
    l.maxImageDimensionCube = 8192;
    l.maxImageArrayLayers = 256;
    l.maxTexelBufferElements = 1u << 27;
    l.maxUniformBufferRange = 65536;
    l.maxStorageBufferRange = 1u << 27;
    l.maxPushConstantsSize = 128;
    l.maxMemoryAllocationCount = 4096;
    l.maxSamplerAllocationCount = 4000;
    l.bufferImageGranularity = 256;
    l.maxBoundDescriptorSets = 8;
    l.maxPerStageDescriptorSamplers = 16;
    l.maxPerStageDescriptorUniformBuffers = 12;
    l.maxPerStageDescriptorStorageBuffers = 8;
    l.maxPerStageDescriptorSampledImages = 16;
    l.maxPerStageDescriptorStorageImages = 8;
    l.maxPerStageDescriptorInputAttachments = 8;
    l.maxPerStageResources = 128;
    l.maxDescriptorSetSamplers = 16;
    l.maxDescriptorSetUniformBuffers = 12;
    l.maxDescriptorSetUniformBuffersDynamic = 8;
    l.maxDescriptorSetStorageBuffers = 8;
    l.maxDescriptorSetStorageBuffersDynamic = 4;
    l.maxDescriptorSetSampledImages = 16;
    l.maxDescriptorSetStorageImages = 8;
    l.maxDescriptorSetInputAttachments = 8;
    l.maxVertexInputAttributes = 16;
    l.maxVertexInputBindings = 16;
    l.maxVertexInputAttributeOffset = 2047;
    l.maxVertexInputBindingStride = 2048;
    l.maxVertexOutputComponents = 64;
    l.maxFragmentInputComponents = 64;
    l.maxFragmentOutputAttachments = 8;
    l.maxFragmentCombinedOutputResources = 16;
    l.maxComputeSharedMemorySize = 16384;
    l.maxComputeWorkGroupCount[0] = 65535;
    l.maxComputeWorkGroupCount[1] = 65535;
    l.maxComputeWorkGroupCount[2] = 65535;
    l.maxComputeWorkGroupInvocations = 256;
    l.maxComputeWorkGroupSize[0] = 256;
    l.maxComputeWorkGroupSize[1] = 256;
    l.maxComputeWorkGroupSize[2] = 64;
    l.subPixelPrecisionBits = 8;
    l.subTexelPrecisionBits = 8;
    l.mipmapPrecisionBits = 8;
    l.maxDrawIndexedIndexValue = UINT32_MAX;
    l.maxDrawIndirectCount = UINT32_MAX;
    l.maxSamplerLodBias = 16.0f;
    l.maxSamplerAnisotropy = 16.0f;
    l.maxViewports = 1;
    l.maxViewportDimensions[0] = 8192;
    l.maxViewportDimensions[1] = 8192;
    l.viewportBoundsRange[0] = -32768.0f;
    l.viewportBoundsRange[1] = 32767.0f;
    l.minMemoryMapAlignment = 256;
    l.minTexelBufferOffsetAlignment = 16;
    l.minUniformBufferOffsetAlignment = 256;
    l.minStorageBufferOffsetAlignment = 256;
    l.maxFramebufferWidth = 8192;
    l.maxFramebufferHeight = 8192;
    l.maxFramebufferLayers = 256;
    l.framebufferColorSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.framebufferDepthSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.framebufferStencilSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.framebufferNoAttachmentsSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.maxColorAttachments = 8;
    l.sampledImageColorSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.sampledImageIntegerSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.sampledImageDepthSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.sampledImageStencilSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.storageImageSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.maxSampleMaskWords = 1;
    l.timestampComputeAndGraphics = VK_TRUE;
    l.timestampPeriod = 1.0f;
    l.maxClipDistances = 0;
    l.maxCullDistances = 0;
    l.maxCombinedClipAndCullDistances = 0;
    l.discreteQueuePriorities = 2;
    l.pointSizeRange[0] = l.pointSizeRange[1] = 1.0f;
    l.lineWidthRange[0] = l.lineWidthRange[1] = 1.0f;
    l.pointSizeGranularity = 1.0f;
    l.lineWidthGranularity = 1.0f;
    l.strictLines = VK_TRUE;
    l.standardSampleLocations = VK_TRUE;
    l.optimalBufferCopyOffsetAlignment = 4;
    l.optimalBufferCopyRowPitchAlignment = 256;
    l.nonCoherentAtomSize = 256;
}
}  // namespace

VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo* info,
    const VkAllocationCallbacks*, VkInstance* output) {
    if (!info || !output) return VK_ERROR_INITIALIZATION_FAILED;
    auto* instance = new (std::nothrow) Instance;
    auto* physical = new (std::nothrow) PhysicalDevice;
    if (!instance || !physical) {
        delete instance;
        delete physical;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    instance->physical = physical;
    physical->instance = instance;
    {
        std::lock_guard lock(g_driver_mutex);
        g_instances.push_back(instance);
        g_physical_devices.push_back(physical);
    }
    *output = make_handle<VkInstance>(instance);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance handle, const VkAllocationCallbacks*) {
    Instance* instance = get_instance(handle);
    if (!instance) return;
    PhysicalDevice* physical = instance->physical;
    {
        std::lock_guard lock(g_driver_mutex);
        g_instances.erase(std::remove(g_instances.begin(), g_instances.end(), instance), g_instances.end());
        if (physical) g_physical_devices.erase(std::remove(g_physical_devices.begin(), g_physical_devices.end(), physical), g_physical_devices.end());
    }
    delete physical;
    delete instance;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(const char* layer, uint32_t* count,
                                                                       VkExtensionProperties* output) {
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    static constexpr VkExtensionProperties extensions[] = {
        {"VK_KHR_surface", 25},
        {"VK_KHR_get_physical_device_properties2", 2},
    };
    return enumerate_host(extensions, count, output);
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t* count, VkLayerProperties* output) {
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    if (!output) { *count = 0; return VK_SUCCESS; }
    *count = 0;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance handle, uint32_t* count, VkPhysicalDevice* output) {
    Instance* instance = get_instance(handle);
    if (!instance || !count) return VK_ERROR_INITIALIZATION_FAILED;
    const VkPhysicalDevice physical[] = {make_handle<VkPhysicalDevice>(instance->physical)};
    return enumerate_host(physical, count, output);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice, VkPhysicalDeviceProperties* properties) {
    if (properties) fill_web_properties(*properties);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures(VkPhysicalDevice, VkPhysicalDeviceFeatures* features) {
    if (features) fill_web_features(*features);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* properties) {
    if (properties) fill_web_memory_properties(*properties);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice, uint32_t* count,
                                                                      VkQueueFamilyProperties* properties) {
    if (!count) return;
    if (!properties) { *count = 1; return; }
    if (*count) {
        properties[0] = web_queue_family_properties();
        *count = 1;
    } else {
        *count = 0;
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice, uint32_t* count,
                                                                       VkQueueFamilyProperties2* properties) {
    if (!count) return;
    if (!properties) { *count = 1; return; }
    if (*count) {
        properties[0].queueFamilyProperties = web_queue_family_properties();
        *count = 1;
    } else {
        *count = 0;
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties2KHR(VkPhysicalDevice device, uint32_t* count,
                                                                          VkQueueFamilyProperties2* properties) {
    nx::vk_webgpu::vkGetPhysicalDeviceQueueFamilyProperties2(device, count, properties);
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice, const char* layer,
                                                                      uint32_t* count, VkExtensionProperties* output) {
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    static constexpr VkExtensionProperties extensions[] = {
        {"VK_KHR_swapchain", 70},
        {"VK_KHR_bind_memory2", 1},
        {"VK_KHR_get_memory_requirements2", 1},
        {"VK_KHR_dedicated_allocation", 3},
        {"VK_KHR_maintenance1", 2},
        {"VK_KHR_maintenance2", 1},
        {"VK_KHR_maintenance3", 1},
    };
    return enumerate_host(extensions, count, output);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                                const VkAllocationCallbacks*, VkDevice* output) {
    if (!get_physical_device(physical) || !info || !output) return VK_ERROR_INITIALIZATION_FAILED;
    auto* device = new (std::nothrow) Device;
    auto* queue = new (std::nothrow) Queue;
    if (!device || !queue) {
        delete device;
        delete queue;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    device->physical = get_physical_device(physical);
    device->queue = queue;
    queue->device = device;
    {
        std::lock_guard lock(g_driver_mutex);
        g_devices.push_back(device);
        g_queues.push_back(queue);
    }
    *output = make_handle<VkDevice>(device);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice handle, const VkAllocationCallbacks*) {
    Device* device = get_device(handle);
    if (!device) return;
    Queue* queue = device->queue;
    {
        std::lock_guard lock(g_driver_mutex);
        g_devices.erase(std::remove(g_devices.begin(), g_devices.end(), device), g_devices.end());
        if (queue) g_queues.erase(std::remove(g_queues.begin(), g_queues.end(), queue), g_queues.end());
    }
    delete queue;
    delete device;
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice handle, uint32_t family, uint32_t index, VkQueue* output) {
    Device* device = get_device(handle);
    if (!output) return;
    *output = (device && family == 0 && index == 0) ? make_handle<VkQueue>(device->queue) : VK_NULL_HANDLE;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice, VkFormat format, VkFormatProperties* properties) {
    if (!properties) return;
    std::memset(properties, 0, sizeof(*properties));
    const int32_t f = static_cast<int32_t>(format);
    if (f == 0 || f > 1000000000) return;
    properties->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
        VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
        VK_FORMAT_FEATURE_BLIT_SRC_BIT |
        VK_FORMAT_FEATURE_BLIT_DST_BIT;
    properties->bufferFeatures = VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT |
        VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
    if (f >= 124 && f <= 130) {
        properties->optimalTilingFeatures = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties(
    VkPhysicalDevice, VkFormat format, VkImageType, VkImageTiling tiling, VkImageUsageFlags, VkImageCreateFlags,
    VkImageFormatProperties* properties) {
    if (!properties || format == VK_FORMAT_UNDEFINED || (tiling != VK_IMAGE_TILING_OPTIMAL && tiling != VK_IMAGE_TILING_LINEAR))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    properties->maxExtent = {16384, 16384, 2048};
    properties->maxMipLevels = 15;
    properties->maxArrayLayers = 256;
    properties->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
    properties->maxResourceSize = 2ull * 1024 * 1024 * 1024;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice device, VkPhysicalDeviceProperties2* properties) {
    if (properties) nx::vk_webgpu::vkGetPhysicalDeviceProperties(device, &properties->properties);
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice device, VkPhysicalDeviceFeatures2* features) {
    if (features) nx::vk_webgpu::vkGetPhysicalDeviceFeatures(device, &features->features);
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties2(VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties2* properties) {
    if (properties) nx::vk_webgpu::vkGetPhysicalDeviceMemoryProperties(device, &properties->memoryProperties);
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2KHR(VkPhysicalDevice device, VkPhysicalDeviceProperties2* properties) {
    nx::vk_webgpu::vkGetPhysicalDeviceProperties2(device, properties);
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2KHR(VkPhysicalDevice device, VkPhysicalDeviceFeatures2* features) {
    nx::vk_webgpu::vkGetPhysicalDeviceFeatures2(device, features);
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties2KHR(VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties2* properties) {
    nx::vk_webgpu::vkGetPhysicalDeviceMemoryProperties2(device, properties);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice, const VkSwapchainCreateInfoKHR* info,
                                                      const VkAllocationCallbacks*, VkSwapchainKHR* output) {
    if (!info || !output || !info->imageExtent.width || !info->imageExtent.height || !info->minImageCount)
        return VK_ERROR_INITIALIZATION_FAILED;
    auto* swapchain = new (std::nothrow) Swapchain;
    if (!swapchain) return VK_ERROR_OUT_OF_HOST_MEMORY;
    swapchain->extent = info->imageExtent;
    swapchain->format = info->imageFormat;
    const uint32_t image_count = std::clamp(info->minImageCount, 2u, 3u);
    swapchain->images.reserve(image_count);
    VkImageCreateInfo image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = info->imageFormat;
    image_info.extent = {info->imageExtent.width, info->imageExtent.height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = std::max(1u, info->imageArrayLayers);
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = info->imageUsage;
    image_info.sharingMode = info->imageSharingMode;
    image_info.queueFamilyIndexCount = info->queueFamilyIndexCount;
    image_info.pQueueFamilyIndices = info->pQueueFamilyIndices;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    for (uint32_t i = 0; i < image_count; ++i) {
        VkImage image = VK_NULL_HANDLE;
        const VkResult result = nx::vk_webgpu::vkCreateImage(VK_NULL_HANDLE, &image_info, nullptr, &image);
        if (result != VK_SUCCESS) {
            for (VkImage created : swapchain->images) nx::vk_webgpu::vkDestroyImage(VK_NULL_HANDLE, created, nullptr);
            delete swapchain;
            return result;
        }
        swapchain->images.push_back(image);
    }
    {
        std::lock_guard lock(g_driver_mutex);
        g_swapchains.push_back(swapchain);
    }
    *output = make_handle<VkSwapchainKHR>(swapchain);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySwapchainKHR(VkDevice, VkSwapchainKHR handle, const VkAllocationCallbacks*) {
    Swapchain* swapchain = get_swapchain(handle);
    if (!swapchain) return;
    {
        std::lock_guard lock(g_driver_mutex);
        g_swapchains.erase(std::remove(g_swapchains.begin(), g_swapchains.end(), swapchain), g_swapchains.end());
    }
    for (VkImage image : swapchain->images) nx::vk_webgpu::vkDestroyImage(VK_NULL_HANDLE, image, nullptr);
    delete swapchain;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainImagesKHR(VkDevice, VkSwapchainKHR handle,
                                                        uint32_t* count, VkImage* images) {
    Swapchain* swapchain = get_swapchain(handle);
    if (!swapchain || !count) return VK_ERROR_OUT_OF_DATE_KHR;
    const uint32_t available = static_cast<uint32_t>(swapchain->images.size());
    if (!images) {
        *count = available;
        return VK_SUCCESS;
    }
    const uint32_t written = std::min(*count, available);
    std::copy_n(swapchain->images.begin(), written, images);
    *count = written;
    return written < available ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice, VkSwapchainKHR handle, uint64_t,
                                                      VkSemaphore, VkFence, uint32_t* index) {
    Swapchain* swapchain = get_swapchain(handle);
    if (!swapchain || !index || swapchain->images.empty()) return VK_ERROR_OUT_OF_DATE_KHR;
    *index = swapchain->next_image++ % static_cast<uint32_t>(swapchain->images.size());
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue queue_handle, const VkPresentInfoKHR* info) {
    if (!get_queue(queue_handle)) return VK_ERROR_DEVICE_LOST;
    if (!info || (info->swapchainCount && (!info->pSwapchains || !info->pImageIndices)))
        return VK_ERROR_INITIALIZATION_FAILED;
    VkResult overall = VK_SUCCESS;
    for (uint32_t i = 0; i < info->swapchainCount; ++i) {
        Swapchain* swapchain = get_swapchain(info->pSwapchains[i]);
        VkResult result = VK_SUCCESS;
        if (!swapchain || info->pImageIndices[i] >= swapchain->images.size()) {
            result = VK_ERROR_OUT_OF_DATE_KHR;
        } else {
            Image* image = get_image(swapchain->images[info->pImageIndices[i]]);
            if (!image) {
                result = VK_ERROR_OUT_OF_DATE_KHR;
            } else {
                try {
                    const std::string message = "{\"op\":\"present\",\"image\":" +
                        std::to_string(image->id) + ",\"readback\":0}";
                    (void)request(message);
                } catch (...) {
                    result = VK_ERROR_DEVICE_LOST;
                    g_device_lost.store(true, std::memory_order_relaxed);
                }
            }
        }
        if (info->pResults) info->pResults[i] = result;
        if (overall == VK_SUCCESS && result != VK_SUCCESS) overall = result;
    }
    return overall;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice) { return VK_SUCCESS; }

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceSupportKHR(
    VkPhysicalDevice, uint32_t family, VkSurfaceKHR, VkBool32* supported) {
    if (!supported) return VK_ERROR_INITIALIZATION_FAILED;
    *supported = family == 0 ? VK_TRUE : VK_FALSE;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
    VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR* caps) {
    if (!caps) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t width = 0, height = 0;
    plat::window_size(width, height);
    caps->minImageCount = 2;
    caps->maxImageCount = 3;
    caps->currentExtent.width = width ? width : 1280u;
    caps->currentExtent.height = height ? height : 720u;
    caps->minImageExtent = {1, 1};
    caps->maxImageExtent = {16384, 16384};
    caps->maxImageArrayLayers = 1;
    caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    caps->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceFormatsKHR(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats) {
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    static constexpr VkSurfaceFormatKHR available[] = {
        {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
        {VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
    };
    if (!formats) {
        *count = 2;
        return VK_SUCCESS;
    }
    const uint32_t written = std::min(*count, 2u);
    std::copy_n(std::begin(available), written, formats);
    *count = written;
    return written < 2 ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfacePresentModesKHR(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkPresentModeKHR* modes) {
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    if (!modes) {
        *count = 1;
        return VK_SUCCESS;
    }
    if (*count == 0) return VK_INCOMPLETE;
    modes[0] = VK_PRESENT_MODE_FIFO_KHR;
    *count = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySurfaceKHR(VkInstance, VkSurfaceKHR, const VkAllocationCallbacks*) {}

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

namespace {
PFN_vkVoidFunction lookup_webgpu_proc(const char* name) {
    if (!name) return nullptr;
#define VK_WEBGPU_PROC(fn) if (std::strcmp(name, #fn) == 0) return reinterpret_cast<PFN_vkVoidFunction>(&nx::vk_webgpu::fn)
    VK_WEBGPU_PROC(vkGetInstanceProcAddr);
    VK_WEBGPU_PROC(vkGetDeviceProcAddr);
    VK_WEBGPU_PROC(vkCreateInstance);
    VK_WEBGPU_PROC(vkDestroyInstance);
    VK_WEBGPU_PROC(vkEnumerateInstanceExtensionProperties);
    VK_WEBGPU_PROC(vkEnumerateInstanceLayerProperties);
    VK_WEBGPU_PROC(vkEnumeratePhysicalDevices);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceProperties);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceFeatures);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceMemoryProperties);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceQueueFamilyProperties);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceQueueFamilyProperties2);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceQueueFamilyProperties2KHR);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceFormatProperties);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceImageFormatProperties);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceProperties2);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceProperties2KHR);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceFeatures2);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceFeatures2KHR);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceMemoryProperties2);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceMemoryProperties2KHR);
    VK_WEBGPU_PROC(vkEnumerateDeviceExtensionProperties);
    VK_WEBGPU_PROC(vkCreateDevice);
    VK_WEBGPU_PROC(vkDestroyDevice);
    VK_WEBGPU_PROC(vkGetDeviceQueue);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceSurfaceSupportKHR);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceSurfaceFormatsKHR);
    VK_WEBGPU_PROC(vkGetPhysicalDeviceSurfacePresentModesKHR);
    VK_WEBGPU_PROC(vkDestroySurfaceKHR);
    VK_WEBGPU_PROC(vkCreateSwapchainKHR);
    VK_WEBGPU_PROC(vkDestroySwapchainKHR);
    VK_WEBGPU_PROC(vkGetSwapchainImagesKHR);
    VK_WEBGPU_PROC(vkAcquireNextImageKHR);
    VK_WEBGPU_PROC(vkQueuePresentKHR);
    VK_WEBGPU_PROC(vkQueueWaitIdle);
    VK_WEBGPU_PROC(vkDeviceWaitIdle);
    VK_WEBGPU_PROC(vkAllocateMemory);
    VK_WEBGPU_PROC(vkFreeMemory);
    VK_WEBGPU_PROC(vkMapMemory);
    VK_WEBGPU_PROC(vkUnmapMemory);
    VK_WEBGPU_PROC(vkMapMemory2);
    VK_WEBGPU_PROC(vkMapMemory2KHR);
    VK_WEBGPU_PROC(vkUnmapMemory2);
    VK_WEBGPU_PROC(vkUnmapMemory2KHR);
    VK_WEBGPU_PROC(vkFlushMappedMemoryRanges);
    VK_WEBGPU_PROC(vkInvalidateMappedMemoryRanges);
    VK_WEBGPU_PROC(vkGetDeviceMemoryCommitment);
    VK_WEBGPU_PROC(vkCreateBuffer);
    VK_WEBGPU_PROC(vkDestroyBuffer);
    VK_WEBGPU_PROC(vkGetBufferMemoryRequirements);
    VK_WEBGPU_PROC(vkGetBufferMemoryRequirements2);
    VK_WEBGPU_PROC(vkGetBufferMemoryRequirements2KHR);
    VK_WEBGPU_PROC(vkBindBufferMemory);
    VK_WEBGPU_PROC(vkBindBufferMemory2);
    VK_WEBGPU_PROC(vkBindBufferMemory2KHR);
    VK_WEBGPU_PROC(vkCreateImage);
    VK_WEBGPU_PROC(vkDestroyImage);
    VK_WEBGPU_PROC(vkCreateImageView);
    VK_WEBGPU_PROC(vkDestroyImageView);
    VK_WEBGPU_PROC(vkCreateSampler);
    VK_WEBGPU_PROC(vkDestroySampler);
    VK_WEBGPU_PROC(vkCreateShaderModule);
    VK_WEBGPU_PROC(vkDestroyShaderModule);
    VK_WEBGPU_PROC(vkGetImageMemoryRequirements);
    VK_WEBGPU_PROC(vkGetImageMemoryRequirements2);
    VK_WEBGPU_PROC(vkGetImageMemoryRequirements2KHR);
    VK_WEBGPU_PROC(vkBindImageMemory);
    VK_WEBGPU_PROC(vkBindImageMemory2);
    VK_WEBGPU_PROC(vkBindImageMemory2KHR);
#undef VK_WEBGPU_PROC
    return nullptr;
}
}  // namespace

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char* name) {
    return lookup_webgpu_proc(name);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice, const char* name) {
    return lookup_webgpu_proc(name);
}

}  // namespace nx::vk_webgpu}  // namespace nx::vk_webgpu
