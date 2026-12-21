#include "vk_webgpu_driver.h"

#include <algorithm>
#include <limits>
#include <new>
#include <type_traits>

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

template <typename Handle>
Handle make_handle(DeviceMemory* memory) {
    if constexpr (std::is_pointer_v<Handle>) return reinterpret_cast<Handle>(memory);
    else return static_cast<Handle>(reinterpret_cast<uintptr_t>(memory));
}

template <typename Handle>
DeviceMemory* get_memory(Handle handle) {
    if constexpr (std::is_pointer_v<Handle>) return reinterpret_cast<DeviceMemory*>(handle);
    else return reinterpret_cast<DeviceMemory*>(static_cast<uintptr_t>(handle));
}

bool range_valid(const DeviceMemory* memory, VkDeviceSize offset, VkDeviceSize size) {
    if (!memory || offset > memory->size) return false;
    if (size == VK_WHOLE_SIZE) size = memory->size - offset;
    return size && size <= memory->size - offset;
}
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
    if (memory->guest_address) wasm::release_guest_memory_address(memory->guest_address);
    delete memory;
}

VkResult map_guest_memory(VkDeviceMemory handle, VkDeviceSize offset, VkDeviceSize size, uint64_t* guest_address) {
    DeviceMemory* memory = get_memory(handle);
    if (!guest_address || !memory || !(memory->properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ||
        memory->mapped || !range_valid(memory, offset, size)) return VK_ERROR_MEMORY_MAP_FAILED;
    if (size == VK_WHOLE_SIZE) size = memory->size - offset;
    memory->mapped = true;
    memory->mapped_offset = offset;
    memory->mapped_size = size;
    *guest_address = memory->guest_address + offset;
    return VK_SUCCESS;
}

void unmap_guest_memory(VkDeviceMemory handle) {
    if (DeviceMemory* memory = get_memory(handle)) {
        memory->mapped = false;
        memory->mapped_offset = 0;
        memory->mapped_size = 0;
    }
}

VkResult flush_guest_memory_ranges(uint32_t count, const VkMappedMemoryRange* ranges) {
    if (count && !ranges) return VK_ERROR_MEMORY_MAP_FAILED;
    for (uint32_t i = 0; i < count; ++i) {
        DeviceMemory* memory = get_memory(ranges[i].memory);
        if (!memory || !memory->mapped || !range_valid(memory, ranges[i].offset, ranges[i].size))
            return VK_ERROR_MEMORY_MAP_FAILED;
    }
    // The WebGPU queue uploader reads dirty guest pages directly at submit time; host-coherent writes need no copy here.
    return VK_SUCCESS;
}

VkResult invalidate_guest_memory_ranges(uint32_t count, const VkMappedMemoryRange* ranges) {
    if (count && !ranges) return VK_ERROR_MEMORY_MAP_FAILED;
    for (uint32_t i = 0; i < count; ++i) {
        DeviceMemory* memory = get_memory(ranges[i].memory);
        if (!memory || !memory->mapped || !range_valid(memory, ranges[i].offset, ranges[i].size))
            return VK_ERROR_MEMORY_MAP_FAILED;
    }
    // GPU-to-CPU readback is completed by the WebGPU queue/fence path before invalidation.
    return VK_SUCCESS;
}

void get_device_memory_commitment(VkDeviceMemory handle, VkDeviceSize* committed) {
    if (committed) {
        DeviceMemory* memory = get_memory(handle);
        *committed = memory ? memory->size : 0;
    }
}

uint64_t device_memory_guest_address(VkDeviceMemory handle) {
    DeviceMemory* memory = get_memory(handle);
    return memory ? memory->guest_address : 0;
}

VkDeviceSize device_memory_size(VkDeviceMemory handle) {
    DeviceMemory* memory = get_memory(handle);
    return memory ? memory->size : 0;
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
    return vkMapMemory2(device, info, data);
}

VKAPI_ATTR VkResult VKAPI_CALL vkUnmapMemory2(VkDevice, const VkMemoryUnmapInfo* info) {
    if (!info) return VK_ERROR_MEMORY_MAP_FAILED;
    unmap_guest_memory(info->memory);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkUnmapMemory2KHR(VkDevice device, const VkMemoryUnmapInfo* info) {
    return vkUnmapMemory2(device, info);
}

}  // namespace nx::vk_webgpu
