#pragma once

#include <cstdint>
#include <vulkan/vulkan.h>

namespace nx::vk_webgpu {

// Vulkan non-dispatchable memory handles are backed by guest-address allocations, not wasm32 pointers.
VkResult allocate_device_memory(const VkMemoryAllocateInfo* info, VkDeviceMemory* memory);
void free_device_memory(VkDeviceMemory memory);
VkResult map_guest_memory(VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, uint64_t* guest_address);
void unmap_guest_memory(VkDeviceMemory memory);
VkResult flush_guest_memory_ranges(uint32_t count, const VkMappedMemoryRange* ranges);
VkResult invalidate_guest_memory_ranges(uint32_t count, const VkMappedMemoryRange* ranges);
void get_device_memory_commitment(VkDeviceMemory memory, VkDeviceSize* committed);
uint64_t device_memory_guest_address(VkDeviceMemory memory);
VkDeviceSize device_memory_size(VkDeviceMemory memory);
void flush_mapped_buffers();

}  // namespace nx::vk_webgpu
