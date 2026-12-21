#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace nx::wasm {

// Sparse 64-bit guest virtual address space backed by committed 4 KiB pages.
// The API deliberately accepts guest addresses, never host pointers.
class GuestMemory {
public:
    static constexpr uint64_t kPageSize = 4 * 1024;

    GuestMemory(uint64_t base, uint64_t size, uint64_t resident_limit);
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    bool commit(uint64_t address, size_t size);
    void decommit(uint64_t address, size_t size);
    bool read(uint64_t address, void* destination, size_t size) const;
    bool write(uint64_t address, const void* source, size_t size);
    bool zero(uint64_t address, size_t size);
    void* pointer(uint64_t address, size_t size);
    bool contains(uint64_t address, size_t size = 1) const;
    uint64_t resident_bytes() const;

private:
    using Page = std::unique_ptr<std::byte[]>;
    Page* page_for(uint64_t page_index);
    const Page* find_page(uint64_t page_index) const;
    bool range_committed(uint64_t first, uint64_t last) const;

    const uint64_t base_;
    const uint64_t size_;
    const uint64_t resident_limit_;
    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, Page> pages_;
};

// One process-wide address space, initialized by nx::memory_init on WebAssembly.
bool initialize_guest_memory(uint64_t base, uint64_t size, uint64_t resident_limit);
bool commit_guest_memory(uint64_t address, size_t size);
void decommit_guest_memory(uint64_t address, size_t size);
bool read_guest_memory(uint64_t address, void* destination, size_t size);
bool write_guest_memory(uint64_t address, const void* source, size_t size);
void* guest_memory_pointer(uint64_t address, size_t size);

}  // namespace nx::wasm
