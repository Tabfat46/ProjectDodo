#include "wasm_guest_memory.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace nx::wasm {

GuestMemory::GuestMemory(uint64_t base, uint64_t size, uint64_t resident_limit)
    : base_(base), size_(size), resident_limit_(resident_limit) {}

bool GuestMemory::contains(uint64_t address, size_t length) const {
    if (address < base_) return false;
    const uint64_t offset = address - base_;
    return offset <= size_ && uint64_t(length) <= size_ - offset;
}

GuestMemory::Page* GuestMemory::page_for(uint64_t index) {
    auto it = pages_.find(index);
    if (it != pages_.end()) return &it->second;
    if (pages_.size() >= resident_limit_ / kPageSize) return nullptr;
    Page page(new (std::nothrow) std::byte[kPageSize]{});
    if (!page) return nullptr;
    return &pages_.emplace(index, std::move(page)).first->second;
}

const GuestMemory::Page* GuestMemory::find_page(uint64_t index) const {
    auto it = pages_.find(index);
    return it == pages_.end() ? nullptr : &it->second;
}

bool GuestMemory::read(uint64_t address, void* destination, size_t length) const {
    if ((!destination && length) || !contains(address, length)) return false;
    auto* out = static_cast<std::byte*>(destination);
    std::lock_guard lock(mutex_);
    while (length) {
        const uint64_t offset = address - base_;
        const uint64_t index = offset / kPageSize;
        const size_t in_page = size_t(offset % kPageSize);
        const size_t count = std::min(length, size_t(kPageSize) - in_page);
        const Page* page = find_page(index);
        if (page) std::memcpy(out, page->get() + in_page, count);
        else std::memset(out, 0, count);
        address += count;
        out += count;
        length -= count;
    }
    return true;
}

bool GuestMemory::write(uint64_t address, const void* source, size_t length) {
    if ((!source && length) || !contains(address, length)) return false;
    if (!length) return true;
    auto* in = static_cast<const std::byte*>(source);
    std::lock_guard lock(mutex_);
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    uint64_t missing = 0;
    for (uint64_t index = first;; ++index) {
        if (pages_.find(index) == pages_.end()) ++missing;
        if (index == last) break;
    }
    if (missing > resident_limit_ / kPageSize - pages_.size()) return false;
    // Allocate every required page before changing guest bytes: budget/allocation failures
    // cannot leave a partially completed cross-page write.
    for (uint64_t index = first;; ++index) {
        if (!page_for(index)) return false;
        if (index == last) break;
    }
    while (length) {
        const uint64_t offset = address - base_;
        const uint64_t index = offset / kPageSize;
        const size_t in_page = size_t(offset % kPageSize);
        const size_t count = std::min(length, size_t(kPageSize) - in_page);
        Page* page = page_for(index);
        if (!page) return false;
        std::memcpy(page->get() + in_page, in, count);
        address += count;
        in += count;
        length -= count;
    }
    return true;
}

bool GuestMemory::zero(uint64_t address, size_t length) {
    if (!contains(address, length)) return false;
    if (!length) return true;
    std::lock_guard lock(mutex_);
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    uint64_t missing = 0;
    for (uint64_t index = first;; ++index) {
        if (pages_.find(index) == pages_.end()) ++missing;
        if (index == last) break;
    }
    if (missing > resident_limit_ / kPageSize - pages_.size()) return false;
    for (uint64_t index = first;; ++index) {
        if (!page_for(index)) return false;
        if (index == last) break;
    }
    while (length) {
        const uint64_t offset = address - base_;
        const uint64_t index = offset / kPageSize;
        const size_t in_page = size_t(offset % kPageSize);
        const size_t count = std::min(length, size_t(kPageSize) - in_page);
        Page* page = page_for(index);
        if (!page) return false;
        std::memset(page->get() + in_page, 0, count);
        address += count;
        length -= count;
    }
    return true;
}

uint64_t GuestMemory::resident_bytes() const {
    std::lock_guard lock(mutex_);
    return uint64_t(pages_.size()) * kPageSize;
}

}  // namespace nx::wasm
