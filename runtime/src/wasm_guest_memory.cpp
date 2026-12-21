#include "wasm_guest_memory.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>

namespace nx::wasm {

namespace {
std::unique_ptr<GuestMemory> g_guest_memory;
}

GuestMemory::Leaf::Leaf() {
    for (auto& page : pages) page.store(nullptr, std::memory_order_relaxed);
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

bool GuestMemory::contains(uint64_t address, size_t length) const {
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
    return leaf->pages[static_cast<size_t>(page_index % kLeafPages)].load(std::memory_order_acquire);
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

    uint64_t missing_count = 0;
    for (uint64_t index = first;; ++index) {
        if (!page_for(index)) ++missing_count;
        if (index == last) break;
    }
    // Decommitted pages are retired, not freed, because a concurrent reader may still hold a direct pointer.
    // Bound total allocated backing as well as currently committed pages so repeated map/unmap cannot exceed the cap.
    const uint64_t allocated = owned_pages_.size();
    const uint64_t page_budget = resident_limit_ / kPageSize;
    if (allocated > page_budget || missing_count > page_budget - allocated) return false;

    try {
        owned_pages_.reserve(owned_pages_.size() + static_cast<size_t>(missing_count));
        // Allocate every page before publishing any of them, preserving all-or-nothing commit semantics.
        std::vector<std::pair<uint64_t, std::unique_ptr<std::byte[]>>> pending;
        pending.reserve(static_cast<size_t>(missing_count));
        for (uint64_t index = first;; ++index) {
            if (!page_for(index)) {
                std::unique_ptr<std::byte[]> page(new (std::nothrow) std::byte[kPageSize]{});
                if (!page) return false;
                pending.emplace_back(index, std::move(page));
            }
            if (index == last) break;
        }

        // Create any missing leaf tables before publishing page pointers.
        const uint64_t first_leaf = first / kLeafPages;
        const uint64_t last_leaf = last / kLeafPages;
        std::vector<std::pair<size_t, std::unique_ptr<Leaf>>> pending_leaves;
        for (uint64_t index = first_leaf; index <= last_leaf; ++index) {
            if (!leaves_[static_cast<size_t>(index)].load(std::memory_order_acquire)) {
                auto leaf = std::make_unique<Leaf>();
                pending_leaves.emplace_back(static_cast<size_t>(index), std::move(leaf));
            }
        }
        owned_leaves_.reserve(owned_leaves_.size() + pending_leaves.size());

        for (auto& entry : pending_leaves) {
            Leaf* raw = entry.second.get();
            owned_leaves_.push_back(std::move(entry.second));
            leaves_[entry.first].store(raw, std::memory_order_release);
        }
        for (auto& entry : pending) {
            const uint64_t index = entry.first;
            std::byte* raw = entry.second.get();
            owned_pages_.push_back(std::move(entry.second));
            Leaf* leaf = leaf_for(index);
            leaf->pages[static_cast<size_t>(index % kLeafPages)].store(raw, std::memory_order_release);
        }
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
        if (leaf && leaf->pages[static_cast<size_t>(index % kLeafPages)].exchange(nullptr, std::memory_order_acq_rel))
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
        address += count;
        in += count;
        length -= count;
    }
    return true;
}

void* GuestMemory::pointer(uint64_t address, size_t length) {
    if (!length || !contains(address, length)) return nullptr;
    const uint64_t offset = address - base_;
    const size_t in_page = size_t(offset % kPageSize);
    if (length > size_t(kPageSize) - in_page) return nullptr;
    std::byte* page = page_for(offset / kPageSize);
    return page ? page + in_page : nullptr;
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

bool read_guest_memory(uint64_t address, void* destination, size_t size) {
    return g_guest_memory && g_guest_memory->read(address, destination, size);
}

bool write_guest_memory(uint64_t address, const void* source, size_t size) {
    return g_guest_memory && g_guest_memory->write(address, source, size);
}

void* guest_memory_pointer(uint64_t address, size_t size) {
    return g_guest_memory ? g_guest_memory->pointer(address, size) : nullptr;
}

}  // namespace nx::wasm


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

}  // namespace nx
