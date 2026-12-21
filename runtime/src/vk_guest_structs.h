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

struct GuestVkSwapchainCreateInfoKHR {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkSwapchainCreateFlagsKHR flags;
    uint32_t _padding1;
    VkSurfaceKHR surface;
    uint32_t minImageCount;
    VkFormat imageFormat;
    VkColorSpaceKHR imageColorSpace;
    VkExtent2D imageExtent;
    uint32_t imageArrayLayers;
    VkImageUsageFlags imageUsage;
    VkSharingMode imageSharingMode;
    uint32_t queueFamilyIndexCount;
    uint32_t _padding2;
    uint64_t pQueueFamilyIndices;
    VkSurfaceTransformFlagBitsKHR preTransform;
    VkCompositeAlphaFlagBitsKHR compositeAlpha;
    VkPresentModeKHR presentMode;
    VkBool32 clipped;
    uint32_t _padding3;
    VkSwapchainKHR oldSwapchain;
};

struct GuestVkPresentInfoKHR {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    uint32_t waitSemaphoreCount;
    uint32_t _padding1;
    uint64_t pWaitSemaphores;
    uint32_t swapchainCount;
    uint32_t _padding2;
    uint64_t pSwapchains;
    uint64_t pImageIndices;
    uint64_t pResults;
};

struct GuestVkImageCreateInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkImageCreateFlags flags;
    VkImageType imageType;
    VkFormat format;
    VkExtent3D extent;
    uint32_t mipLevels;
    uint32_t arrayLayers;
    VkSampleCountFlagBits samples;
    VkImageTiling tiling;
    VkImageUsageFlags usage;
    VkSharingMode sharingMode;
    uint32_t queueFamilyIndexCount;
    uint32_t _padding1;
    uint64_t pQueueFamilyIndices;
    VkImageLayout initialLayout;
    uint32_t _padding2;
};

struct GuestVkImageViewCreateInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkImageViewCreateFlags flags;
    uint32_t _padding1;
    VkImage image;
    VkImageViewType viewType;
    VkFormat format;
    VkComponentMapping components;
    VkImageSubresourceRange subresourceRange;
};

struct GuestVkSamplerCreateInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkSamplerCreateFlags flags;
    VkFilter magFilter;
    VkFilter minFilter;
    VkSamplerMipmapMode mipmapMode;
    VkSamplerAddressMode addressModeU;
    VkSamplerAddressMode addressModeV;
    VkSamplerAddressMode addressModeW;
    float mipLodBias;
    VkBool32 anisotropyEnable;
    float maxAnisotropy;
    VkBool32 compareEnable;
    VkCompareOp compareOp;
    float minLod;
    float maxLod;
    VkBorderColor borderColor;
    VkBool32 unnormalizedCoordinates;
};

struct GuestVkShaderModuleCreateInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkShaderModuleCreateFlags flags;
    uint32_t _padding1;
    uint64_t codeSize;
    uint64_t pCode;
};

struct GuestVkImageMemoryRequirementsInfo2 {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkImage image;
};

struct GuestVkBindImageMemoryInfo {
    VkStructureType sType;
    uint32_t _padding0;
    uint64_t pNext;
    VkImage image;
    VkDeviceMemory memory;
    VkDeviceSize memoryOffset;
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
static_assert(sizeof(GuestVkSwapchainCreateInfoKHR) == 104);
static_assert(sizeof(GuestVkPresentInfoKHR) == 64);
static_assert(sizeof(GuestVkImageCreateInfo) == 88);
static_assert(sizeof(GuestVkImageViewCreateInfo) == 80);
static_assert(sizeof(GuestVkSamplerCreateInfo) == 80);
static_assert(sizeof(GuestVkShaderModuleCreateInfo) == 40);
static_assert(sizeof(GuestVkImageMemoryRequirementsInfo2) == 24);
static_assert(sizeof(GuestVkBindImageMemoryInfo) == 40);
static_assert(sizeof(GuestVkBufferMemoryRequirementsInfo2) == 24);
static_assert(sizeof(GuestVkBindBufferMemoryInfo) == 40);
static_assert(sizeof(GuestVkMemoryRequirements2) == 40);

}  // namespace nx::vk
