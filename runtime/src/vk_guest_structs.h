// Guest-side Vulkan ABI records used at the AArch64 -> wasm32 bridge.
#pragma once

#include <cstdint>
#include <vulkan/vulkan.h>

namespace nx::vk {

struct GuestVkMemoryAllocateInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkDeviceSize allocationSize;
    uint32_t memoryTypeIndex;
    uint32_t _padding1;
};

struct GuestVkMappedMemoryRange {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkDeviceMemory memory;
    VkDeviceSize offset;
    VkDeviceSize size;
};

struct GuestVkMemoryMapInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkMemoryMapFlags flags;
    uint32_t _padding1;
    VkDeviceMemory memory;
    VkDeviceSize offset;
    VkDeviceSize size;
};

struct GuestVkMemoryUnmapInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkMemoryUnmapFlags flags;
    uint32_t _padding1;
    VkDeviceMemory memory;
};

struct GuestVkBufferCreateInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkBufferCreateFlags flags;
    uint32_t _padding1;
    VkDeviceSize size;
    VkBufferUsageFlags usage;
    VkSharingMode sharingMode;
    uint32_t queueFamilyIndexCount;
    uint32_t _padding2;
    uint64_t pQueueFamilyIndices;
};

struct GuestVkBufferMemoryRequirementsInfo2 {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkBuffer buffer;
};

struct GuestVkBindBufferMemoryInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkBuffer buffer;
    VkDeviceMemory memory;
    VkDeviceSize memoryOffset;
};

struct GuestVkMemoryRequirements2 {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkMemoryRequirements memoryRequirements;
};

static_assert(sizeof(GuestVkMemoryAllocateInfo) == 32);
static_assert(sizeof(GuestVkMappedMemoryRange) == 40);
static_assert(sizeof(GuestVkMemoryMapInfo) == 48);
static_assert(sizeof(GuestVkMemoryUnmapInfo) == 32);
static_assert(sizeof(GuestVkBufferCreateInfo) == 56);
static_assert(sizeof(GuestVkBufferMemoryRequirementsInfo2) == 24);
static_assert(sizeof(GuestVkBindBufferMemoryInfo) == 40);
static_assert(sizeof(GuestVkMemoryRequirements2) == 40);

}  // namespace nx::vk
