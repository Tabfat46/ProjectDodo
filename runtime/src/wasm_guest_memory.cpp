#include "wasm_guest_memory.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <new>

namespace nx::wasm {

namespace {
std::unique_ptr<GuestMemory> g_guest_memory;
struct AddressArena {
    uint64_t base = 0;
    uint64_t size = 0;
    std::mutex mutex;
    std::map<uint64_t, uint64_t> free_ranges;
    std::map<uint64_t, uint64_t> allocations;
};
std::unique_ptr<AddressArena> g_address_arena;
}

GuestMemory::Leaf::Leaf() {
    for (auto& page : pages) {
        page.data.store(nullptr, std::memory_order_relaxed);
        page.block_base.store(nullptr, std::memory_order_relaxed);
        page.dirty.store(false, std::memory_order_relaxed);
    }
}

GuestMemory::GuestMemory(uint64_t base, uint64_t size, uint64_t resident_limit)
    : base_(base), size_(size), resident_limit_(resident_limit) {
    const uint64_t page_count = (size + kPageSize - 1) / kPageSize;
    const uint64_t leaf_count = (page_count + kLeafPages - 1) / kLeafPages;
    if (leaf_count > std::numeric_limits<size_t>::max()) throw std::bad_alloc();
    leaf_count_ = static_cast<size_t>(leaf_count);
    leaves_ = std::make_unique<std::atomic<Leaf*>[]>(leaf_count_);
    for (size_t i = 0; i < leaf_count_; ++i) leaves_[i].store(nullptr, std::memory_order_relaxed);
}

bool GuestMemory::contains(uint64_t address, uint64_t length) const {
    if (address < base_) return false;
    const uint64_t offset = address - base_;
    return offset <= size_ && uint64_t(length) <= size_ - offset;
}

GuestMemory::Leaf* GuestMemory::leaf_for(uint64_t page_index) const noexcept {
    const uint64_t leaf_index = page_index / kLeafPages;
    if (leaf_index >= leaf_count_) return nullptr;
    return leaves_[static_cast<size_t>(leaf_index)].load(std::memory_order_acquire);
}

std::byte* GuestMemory::page_for(uint64_t page_index) const noexcept {
    Leaf* leaf = leaf_for(page_index);
    if (!leaf) return nullptr;
    return leaf->pages[static_cast<size_t>(page_index % kLeafPages)].data.load(std::memory_order_acquire);
}

std::byte* GuestMemory::block_for(uint64_t page_index) const noexcept {
    Leaf* leaf = leaf_for(page_index);
    if (!leaf) return nullptr;
    return leaf->pages[static_cast<size_t>(page_index % kLeafPages)].block_base.load(std::memory_order_acquire);
}

bool GuestMemory::range_committed(uint64_t first, uint64_t last) const noexcept {
    for (uint64_t index = first;; ++index) {
        if (!page_for(index)) return false;
        if (index == last) break;
    }
    return true;
}

bool GuestMemory::commit(uint64_t address, size_t length) {
    if (!contains(address, length)) return false;
    if (!length) return true;
    if ((address - base_) % kPageSize || length % kPageSize) return false;

    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    std::lock_guard lock(allocation_mutex_);

    struct PendingBlock {
        uint64_t first_page;
        uint64_t page_count;
        std::unique_ptr<std::byte[]> bytes;
    };
    std::vector<PendingBlock> pending;
    uint64_t missing_count = 0;
    try {
        // Allocate one contiguous host block for each run of missing guest pages. This lets large guest buffers
        // (vertex data, textures, movie buffers) be exposed as one host span when their commit was contiguous.
        for (uint64_t index = first; index <= last;) {
            if (page_for(index)) {
                ++index;
                continue;
            }
            const uint64_t run_first = index;
            do {
                ++missing_count;
                ++index;
            } while (index <= last && !page_for(index));
            const uint64_t run_pages = index - run_first;
            const size_t run_bytes = static_cast<size_t>(run_pages * kPageSize);
            std::unique_ptr<std::byte[]> block(new (std::nothrow) std::byte[run_bytes]{});
            if (!block) return false;
            pending.push_back({run_first, run_pages, std::move(block)});
        }

        const uint64_t page_budget = resident_limit_ / kPageSize;
        if (allocated_pages_ > page_budget || missing_count > page_budget - allocated_pages_) return false;

        // Make the leaf tables needed by the pending runs before publishing any page pointers.
        std::vector<std::pair<size_t, std::unique_ptr<Leaf>>> pending_leaves;
        for (const PendingBlock& block : pending) {
            const uint64_t block_last = block.first_page + block.page_count - 1;
            for (uint64_t index = block.first_page; index <= block_last;) {
                const size_t leaf_index = static_cast<size_t>(index / kLeafPages);
                if (!leaves_[leaf_index].load(std::memory_order_acquire) &&
                    (pending_leaves.empty() || pending_leaves.back().first != leaf_index))
                    pending_leaves.emplace_back(leaf_index, std::make_unique<Leaf>());
                index = std::min<uint64_t>(block_last + 1, (uint64_t(leaf_index) + 1) * kLeafPages);
            }
        }
        owned_blocks_.reserve(owned_blocks_.size() + pending.size());
        reverse_blocks_.reserve(reverse_blocks_.size() + pending.size());
        owned_leaves_.reserve(owned_leaves_.size() + pending_leaves.size());

        for (auto& entry : pending_leaves) {
            Leaf* raw = entry.second.get();
            owned_leaves_.push_back(std::move(entry.second));
            leaves_[entry.first].store(raw, std::memory_order_release);
        }
        for (auto& block : pending) {
            std::byte* base = block.bytes.get();
            reverse_blocks_.push_back({reinterpret_cast<uintptr_t>(base),
                                       base_ + block.first_page * kPageSize,
                                       static_cast<size_t>(block.page_count * kPageSize)});
            owned_blocks_.push_back(std::move(block.bytes));
            for (uint64_t page = 0; page < block.page_count; ++page) {
                const uint64_t index = block.first_page + page;
                Leaf* leaf = leaf_for(index);
                auto& entry = leaf->pages[static_cast<size_t>(index % kLeafPages)];
                entry.block_base.store(base, std::memory_order_relaxed);
                entry.dirty.store(false, std::memory_order_relaxed);
                entry.data.store(base + static_cast<size_t>(page * kPageSize), std::memory_order_release);
            }
        }
        allocated_pages_ += missing_count;
        resident_pages_.fetch_add(missing_count, std::memory_order_relaxed);
    } catch (...) {
        return false;
    }
    return true;
}

void GuestMemory::decommit(uint64_t address, size_t length) {
    if (!contains(address, length) || !length) return;
    if ((address - base_) % kPageSize || length % kPageSize) return;
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    std::lock_guard lock(allocation_mutex_);
    uint64_t removed = 0;
    for (uint64_t index = first;; ++index) {
        Leaf* leaf = leaf_for(index);
        if (leaf && leaf->pages[static_cast<size_t>(index % kLeafPages)].data.exchange(nullptr, std::memory_order_acq_rel))
            ++removed;
        if (index == last) break;
    }
    resident_pages_.fetch_sub(removed, std::memory_order_relaxed);
    // Retired storage remains allocated until destruction so readers that raced decommit never dereference freed pages.
}

bool GuestMemory::read(uint64_t address, void* destination, size_t length) const {
    if ((!destination && length) || !contains(address, length)) return false;
    if (!length) return true;
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    if (!range_committed(first, last)) return false;

    auto* out = static_cast<std::byte*>(destination);
    while (length) {
        const uint64_t offset = address - base_;
        const uint64_t index = offset / kPageSize;
        const size_t in_page = size_t(offset % kPageSize);
        const size_t count = std::min(length, size_t(kPageSize) - in_page);
        std::byte* page = page_for(index);
        if (!page) return false;
        std::memcpy(out, page + in_page, count);
        address += count;
        out += count;
        length -= count;
    }
    return true;
}

bool GuestMemory::write(uint64_t address, const void* source, size_t length) {
    if ((!source && length) || !contains(address, length)) return false;
    if (!length) return true;
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    if (!range_committed(first, last)) return false;

    auto* in = static_cast<const std::byte*>(source);
    while (length) {
        const uint64_t offset = address - base_;
        const uint64_t index = offset / kPageSize;
        const size_t in_page = size_t(offset % kPageSize);
        const size_t count = std::min(length, size_t(kPageSize) - in_page);
        std::byte* page = page_for(index);
        if (!page) return false;
        std::memcpy(page + in_page, in, count);
        if (Leaf* leaf = leaf_for(index)) leaf->pages[static_cast<size_t>(index % kLeafPages)].dirty.store(true, std::memory_order_relaxed);
        address += count;
        in += count;
        length -= count;
    }
    return true;
}

void* GuestMemory::pointer(uint64_t address, size_t length) {
    if (!length || !contains(address, length)) return nullptr;
    const uint64_t offset = address - base_;
    const uint64_t first = offset / kPageSize;
    const uint64_t last = (offset + uint64_t(length) - 1) / kPageSize;
    std::byte* first_page = page_for(first);
    std::byte* block_base = block_for(first);
    if (!first_page || !block_base) return nullptr;
    for (uint64_t index = first + 1; index <= last; ++index) {
        std::byte* page = page_for(index);
        if (!page || block_for(index) != block_base ||
            page != first_page + static_cast<size_t>((index - first) * kPageSize)) return nullptr;
    }
    return first_page + size_t(offset % kPageSize);
}

uint64_t GuestMemory::address(const void* pointer) const {
    if (!pointer) return 0;
    const uintptr_t host = reinterpret_cast<uintptr_t>(pointer);
    std::lock_guard lock(allocation_mutex_);
    for (const HostBlock& block : reverse_blocks_) {
        if (host >= block.host && host - block.host < block.size)
            return block.guest + uint64_t(host - block.host);
    }
    return 0;
}

void* GuestMemory::write_pointer(uint64_t address, size_t length) {
    void* result = pointer(address, length);
    if (!result) return nullptr;
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    for (uint64_t index = first; index <= last; ++index) {
        Leaf* leaf = leaf_for(index);
        if (leaf) leaf->pages[static_cast<size_t>(index % kLeafPages)].dirty.store(true, std::memory_order_relaxed);
    }
    return result;
}

bool GuestMemory::range_dirty(uint64_t address, size_t length) const {
    if (!length || !contains(address, length)) return false;
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    for (uint64_t index = first; index <= last; ++index) {
        Leaf* leaf = leaf_for(index);
        if (!leaf) return false;
        const auto& entry = leaf->pages[static_cast<size_t>(index % kLeafPages)];
        if (!entry.data.load(std::memory_order_acquire)) return false;
        if (entry.dirty.load(std::memory_order_relaxed)) return true;
    }
    return false;
}

void GuestMemory::clear_dirty(uint64_t address, size_t length) {
    if (!length || !contains(address, length)) return;
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    for (uint64_t index = first; index <= last; ++index) {
        Leaf* leaf = leaf_for(index);
        if (leaf) leaf->pages[static_cast<size_t>(index % kLeafPages)].dirty.store(false, std::memory_order_relaxed);
    }
}

bool GuestMemory::zero(uint64_t address, size_t length) {
    if (!contains(address, length)) return false;
    if (!length) return true;
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    if (!range_committed(first, last)) return false;

    while (length) {
        const uint64_t offset = address - base_;
        const uint64_t index = offset / kPageSize;
        const size_t in_page = size_t(offset % kPageSize);
        const size_t count = std::min(length, size_t(kPageSize) - in_page);
        std::byte* page = page_for(index);
        if (!page) return false;
        std::memset(page + in_page, 0, count);
        if (Leaf* leaf = leaf_for(index)) leaf->pages[static_cast<size_t>(index % kLeafPages)].dirty.store(true, std::memory_order_relaxed);
        address += count;
        length -= count;
    }
    return true;
}

uint64_t GuestMemory::resident_bytes() const {
    return resident_pages_.load(std::memory_order_relaxed) * kPageSize;
}

bool initialize_guest_memory(uint64_t base, uint64_t size, uint64_t resident_limit) {
    try {
        g_address_arena.reset();
        g_guest_memory = std::make_unique<GuestMemory>(base, size, resident_limit);
        return true;
    } catch (...) {
        return false;
    }
}

bool commit_guest_memory(uint64_t address, size_t size) {
    return g_guest_memory && g_guest_memory->commit(address, size);
}

void decommit_guest_memory(uint64_t address, size_t size) {
    if (g_guest_memory) g_guest_memory->decommit(address, size);
}

bool zero_guest_memory(uint64_t address, size_t size) {
    return g_guest_memory && g_guest_memory->zero(address, size);
}

bool initialize_guest_memory_arena(uint64_t base, uint64_t size) {
    if (!g_guest_memory || !size || (base % GuestMemory::kPageSize) || (size % GuestMemory::kPageSize) ||
        !g_guest_memory->contains(base, size)) return false;
    try {
        auto arena = std::make_unique<AddressArena>();
        arena->base = base;
        arena->size = size;
        arena->free_ranges.emplace(base, size);
        g_address_arena = std::move(arena);
        return true;
    } catch (...) {
        return false;
    }
}

bool allocate_guest_memory_address(uint64_t size, uint64_t alignment, uint64_t& address) {
    if (!g_guest_memory || !g_address_arena || !size) return false;
    const uint64_t page = GuestMemory::kPageSize;
    alignment = std::max(alignment, page);
    if ((alignment & (alignment - 1)) != 0 || size > std::numeric_limits<size_t>::max()) return false;
    if (size > std::numeric_limits<uint64_t>::max() - (page - 1)) return false;
    const uint64_t rounded = (size + page - 1) & ~(page - 1);
    if (rounded > std::numeric_limits<size_t>::max()) return false;
    std::lock_guard lock(g_address_arena->mutex);
    for (auto it = g_address_arena->free_ranges.begin(); it != g_address_arena->free_ranges.end(); ++it) {
        const uint64_t start = it->first, length = it->second;
        if (start > std::numeric_limits<uint64_t>::max() - (alignment - 1)) continue;
        const uint64_t aligned = (start + alignment - 1) & ~(alignment - 1);
        if (aligned < start || aligned - start > length || rounded > length - (aligned - start)) continue;
        if (!g_guest_memory->commit(aligned, static_cast<size_t>(rounded)) ||
            !g_guest_memory->zero(aligned, static_cast<size_t>(rounded))) return false;

        const uint64_t end = aligned + rounded;
        const uint64_t old_end = start + length;
        const bool has_prefix = aligned > start;
        const bool has_suffix = end < old_end;
        try {
            if (has_suffix) g_address_arena->free_ranges.emplace(end, old_end - end);
            g_address_arena->allocations.emplace(aligned, rounded);
        } catch (...) {
            if (has_suffix) g_address_arena->free_ranges.erase(end);
            g_address_arena->allocations.erase(aligned);
            return false;
        }
        if (has_prefix) it->second = aligned - start;
        else g_address_arena->free_ranges.erase(it);
        address = aligned;
        return true;
    }
    return false;
}

bool release_guest_memory_address(uint64_t address) {
    if (!g_address_arena) return false;
    std::lock_guard lock(g_address_arena->mutex);
    auto allocation = g_address_arena->allocations.find(address);
    if (allocation == g_address_arena->allocations.end()) return false;
    uint64_t start = allocation->first, length = allocation->second;
    auto next = g_address_arena->free_ranges.lower_bound(start);
    auto previous = next == g_address_arena->free_ranges.begin() ? g_address_arena->free_ranges.end() : std::prev(next);
    const bool merge_previous = previous != g_address_arena->free_ranges.end() &&
                                previous->first + previous->second == start;
    if (merge_previous) {
        start = previous->first;
        length += previous->second;
    }
    next = g_address_arena->free_ranges.lower_bound(address);
    const bool merge_next = next != g_address_arena->free_ranges.end() &&
                            address + allocation->second == next->first;
    if (merge_next) length += next->second;
    try {
        if (merge_previous) previous->second = length;
        else g_address_arena->free_ranges.emplace(start, length);
    } catch (...) {
        return false;
    }
    if (merge_next) g_address_arena->free_ranges.erase(next);
    g_address_arena->allocations.erase(allocation);
    // Backing pages remain committed and are zeroed on the next allocation, avoiding unsafe concurrent frees.
    return true;
}

bool read_guest_memory(uint64_t address, void* destination, size_t size) {
    return g_guest_memory && g_guest_memory->read(address, destination, size);
}

bool write_guest_memory(uint64_t address, const void* source, size_t size) {
    return g_guest_memory && g_guest_memory->write(address, source, size);
}

void* guest_memory_pointer(uint64_t address, size_t size) {
    return g_guest_memory ? g_guest_memory->pointer(address, size) : nullptr;
}
uint64_t guest_memory_address(const void* pointer) {
    return g_guest_memory ? g_guest_memory->address(pointer) : 0;
}

void* guest_memory_write_pointer(uint64_t address, size_t size) {
    return g_guest_memory ? g_guest_memory->write_pointer(address, size) : nullptr;
}

bool guest_memory_range_dirty(uint64_t address, size_t size) {
    return g_guest_memory && g_guest_memory->range_dirty(address, size);
}

void clear_guest_memory_dirty(uint64_t address, size_t size) {
    if (g_guest_memory) g_guest_memory->clear_dirty(address, size);
}

}  // namespace nx::wasm

namespace nx {
uint64_t wasm_guest_address(const void* pointer) {
    return wasm::guest_memory_address(pointer);
}
}  // namespace nx


namespace nx {

bool wasm_guest_read(uint64_t address, void* destination, size_t size) {
    return wasm::read_guest_memory(address, destination, size);
}

bool wasm_guest_write(uint64_t address, const void* source, size_t size) {
    return wasm::write_guest_memory(address, source, size);
}

void* wasm_guest_pointer(uint64_t address, size_t size) {
    return wasm::guest_memory_pointer(address, size);
}

void* wasm_guest_write_pointer(uint64_t address, size_t size) {
    return wasm::guest_memory_write_pointer(address, size);
}

bool wasm_guest_range_dirty(uint64_t address, size_t size) {
    return wasm::guest_memory_range_dirty(address, size);
}

void wasm_guest_clear_dirty(uint64_t address, size_t size) {
    wasm::clear_guest_memory_dirty(address, size);
}

}  // namespace nx
