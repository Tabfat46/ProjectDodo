#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace nx::wasm {

// Sparse 64-bit guest virtual address space. A two-level atomic page table makes guest loads/stores
// lock-free after commit; page storage is stable until GuestMemory is destroyed.
class GuestMemory {
public:
    static constexpr uint64_t kPageSize = 4 * 1024;
    static constexpr uint64_t kLeafPages = 1024;

    GuestMemory(uint64_t base, uint64_t size, uint64_t resident_limit);
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    bool commit(uint64_t address, size_t size);
    void decommit(uint64_t address, size_t size);
    bool read(uint64_t address, void* destination, size_t size) const;
    bool write(uint64_t address, const void* source, size_t size);
    bool zero(uint64_t address, size_t size);
    void* pointer(uint64_t address, size_t size);
    uint64_t address(const void* pointer) const;
    void* write_pointer(uint64_t address, size_t size);
    bool range_dirty(uint64_t address, size_t size) const;
    void clear_dirty(uint64_t address, size_t size);
    bool contains(uint64_t address, uint64_t size = 1) const;
    uint64_t resident_bytes() const;

private:
    using Page = std::byte[];
    struct PageEntry {
        std::atomic<std::byte*> data{nullptr};
        std::atomic<std::byte*> block_base{nullptr};
        std::atomic<bool> dirty{false};
    };
    struct Leaf {
        std::array<PageEntry, kLeafPages> pages;
        Leaf();
    };

    Leaf* leaf_for(uint64_t page_index) const noexcept;
    std::byte* page_for(uint64_t page_index) const noexcept;
    std::byte* block_for(uint64_t page_index) const noexcept;
    bool range_committed(uint64_t first, uint64_t last) const noexcept;

    const uint64_t base_;
    const uint64_t size_;
    const uint64_t resident_limit_;
    size_t leaf_count_ = 0;
    std::unique_ptr<std::atomic<Leaf*>[]> leaves_;
    mutable std::mutex allocation_mutex_;
    std::vector<std::unique_ptr<Leaf>> owned_leaves_;
    std::vector<std::unique_ptr<std::byte[]>> owned_blocks_;
    struct HostBlock { uintptr_t host; uint64_t guest; size_t size; };
    std::vector<HostBlock> reverse_blocks_;
    uint64_t allocated_pages_ = 0;  // includes retired pages retained for readers racing decommit
    std::atomic<uint64_t> resident_pages_{0};
};

// One process-wide address space, initialized by nx::memory_init on WebAssembly.
bool initialize_guest_memory(uint64_t base, uint64_t size, uint64_t resident_limit);
bool commit_guest_memory(uint64_t address, size_t size);
void decommit_guest_memory(uint64_t address, size_t size);
bool zero_guest_memory(uint64_t address, size_t size);
bool read_guest_memory(uint64_t address, void* destination, size_t size);
bool write_guest_memory(uint64_t address, const void* source, size_t size);
void* guest_memory_pointer(uint64_t address, size_t size);
uint64_t guest_memory_address(const void* pointer);
void* guest_memory_write_pointer(uint64_t address, size_t size);
bool guest_memory_range_dirty(uint64_t address, size_t size);
void clear_guest_memory_dirty(uint64_t address, size_t size);
bool initialize_guest_memory_arena(uint64_t base, uint64_t size);
bool allocate_guest_memory_address(uint64_t size, uint64_t alignment, uint64_t& address);
bool release_guest_memory_address(uint64_t address);

}  // namespace nx::wasm
