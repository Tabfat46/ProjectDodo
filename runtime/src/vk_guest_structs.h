// Guest-side Vulkan ABI records used at the AArch64 -> wasm32 bridge.
#pragma once

#include <cstdint>
#include <vulkan/vulkan.h>

namespace nx::vk {

struct GuestVkApplicationInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    uint64_t pApplicationName;
    uint32_t applicationVersion;
    uint32_t _padding1;
    uint64_t pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
};

struct GuestVkInstanceCreateInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkInstanceCreateFlags flags;
    uint32_t _padding1;
    uint64_t pApplicationInfo;
    uint32_t enabledLayerCount;
    uint32_t _padding2;
    uint64_t ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    uint32_t _padding3;
    uint64_t ppEnabledExtensionNames;
};

struct GuestVkDeviceQueueCreateInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkDeviceQueueCreateFlags flags;
    uint32_t queueFamilyIndex;
    uint32_t queueCount;
    uint32_t _padding1;
    uint64_t pQueuePriorities;
};

struct GuestVkDeviceCreateInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkDeviceCreateFlags flags;
    uint32_t queueCreateInfoCount;
    uint32_t _padding1;
    uint64_t pQueueCreateInfos;
    uint32_t enabledLayerCount;
    uint32_t _padding2;
    uint64_t ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    uint32_t _padding3;
    uint64_t ppEnabledExtensionNames;
    uint64_t pEnabledFeatures;
};

struct GuestVkQueueFamilyProperties2 {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkQueueFamilyProperties queueFamilyProperties;
};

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

static_assert(sizeof(GuestVkApplicationInfo) == 48);
static_assert(sizeof(GuestVkInstanceCreateInfo) == 64);
static_assert(sizeof(GuestVkDeviceQueueCreateInfo) == 40);
static_assert(sizeof(GuestVkDeviceCreateInfo) == 72);
static_assert(sizeof(GuestVkQueueFamilyProperties2) == 40);
static_assert(sizeof(GuestVkMemoryAllocateInfo) == 32);
static_assert(sizeof(GuestVkMappedMemoryRange) == 40);
static_assert(sizeof(GuestVkMemoryMapInfo) == 48);
static_assert(sizeof(GuestVkMemoryUnmapInfo) == 32);
static_assert(sizeof(GuestVkBufferCreateInfo) == 56);
static_assert(sizeof(GuestVkBufferMemoryRequirementsInfo2) == 24);
static_assert(sizeof(GuestVkBindBufferMemoryInfo) == 40);
static_assert(sizeof(GuestVkMemoryRequirements2) == 40);

}  // namespace nx::vk
