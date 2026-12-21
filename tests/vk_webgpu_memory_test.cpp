#include "vk_webgpu_driver.h"
#include "vk_webgpu_protocol.h"
#include "vk_guest_structs.h"
#include "wasm_guest_memory.h"

#include <cassert>
#include <cstdint>
#include <iostream>

namespace nx::vk_webgpu {
// The native memory test exercises allocation/mapping, not the browser message transport.
void send_oneway(const std::string&, const uint8_t*, size_t) {}
Message request(const std::string&, const uint8_t*, size_t) { return {}; }
}
namespace nx::plat {
void window_size(uint32_t& width, uint32_t& height) { width = 1280; height = 720; }
}

int main() {
    constexpr uint64_t base = 0x1000000000ull;
    constexpr uint64_t page = 0x1000;
    assert(nx::wasm::initialize_guest_memory(base, 0x10000000, 16 * page));
    assert(nx::wasm::initialize_guest_memory_arena(base + 0x1000000, 0x1000000));

    VkMemoryAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    info.allocationSize = 8192;
    info.memoryTypeIndex = 1;  // host-visible, coherent
    VkDeviceMemory memory = VK_NULL_HANDLE;
    assert(nx::vk_webgpu::allocate_device_memory(&info, &memory) == VK_SUCCESS);
    assert(memory != VK_NULL_HANDLE);

    uint64_t guest_address = 0;
    assert(nx::vk_webgpu::map_guest_memory(memory, 0, VK_WHOLE_SIZE, &guest_address) == VK_SUCCESS);
    assert(guest_address >= base + 0x1000000);
    assert(guest_address % page == 0);
    assert(nx::wasm::guest_memory_pointer(guest_address, 8192) != nullptr);

    const uint32_t marker = 0xD0D01234;
    assert(nx::wasm::write_guest_memory(guest_address + 64, &marker, sizeof(marker)));
    assert(nx::wasm::guest_memory_range_dirty(guest_address, 8192));

    VkMappedMemoryRange range{};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = memory;
    range.offset = 0;
    range.size = VK_WHOLE_SIZE;
    assert(nx::vk_webgpu::flush_guest_memory_ranges(1, &range) == VK_SUCCESS);

    uint64_t duplicate_map = 0;
    assert(nx::vk_webgpu::map_guest_memory(memory, 0, VK_WHOLE_SIZE, &duplicate_map) == VK_ERROR_MEMORY_MAP_FAILED);
    nx::vk_webgpu::unmap_guest_memory(memory);
    assert(nx::vk_webgpu::map_guest_memory(memory, 0, VK_WHOLE_SIZE, &duplicate_map) == VK_SUCCESS);
    assert(duplicate_map == guest_address);

    uint32_t copied = 0;
    assert(nx::wasm::read_guest_memory(duplicate_map + 64, &copied, sizeof(copied)));
    assert(copied == marker);
    nx::vk_webgpu::unmap_guest_memory(memory);
    nx::vk_webgpu::free_device_memory(memory);

    info.memoryTypeIndex = 0;  // device-local memory is deliberately not CPU-mappable
    VkDeviceMemory device_local = VK_NULL_HANDLE;
    assert(nx::vk_webgpu::allocate_device_memory(&info, &device_local) == VK_SUCCESS);
    assert(nx::vk_webgpu::map_guest_memory(device_local, 0, VK_WHOLE_SIZE, &guest_address) == VK_ERROR_MEMORY_MAP_FAILED);
    nx::vk_webgpu::free_device_memory(device_local);

    std::cout << "WebGPU Vulkan guest-memory mapping: all checks passed\n";
}
