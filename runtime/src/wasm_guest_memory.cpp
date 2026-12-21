#include "wasm_guest_memory.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <vector>

namespace nx::wasm {

namespace {
std::unique_ptr<GuestMemory> g_guest_memory;
}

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

bool GuestMemory::range_committed(uint64_t first, uint64_t last) const {
    for (uint64_t index = first;; ++index) {
        if (pages_.find(index) == pages_.end()) return false;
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
    std::lock_guard lock(mutex_);

    std::vector<uint64_t> missing;
    std::vector<uint64_t> inserted;
    try {
        for (uint64_t index = first;; ++index) {
            if (pages_.find(index) == pages_.end()) missing.push_back(index);
            if (index == last) break;
        }
        if (missing.size() > resident_limit_ / kPageSize - pages_.size()) return false;
        inserted.reserve(missing.size());
        for (uint64_t index : missing) {
            Page page(new (std::nothrow) std::byte[kPageSize]{});
            if (!page) {
                for (uint64_t added : inserted) pages_.erase(added);
                return false;
            }
            pages_.emplace(index, std::move(page));
            inserted.push_back(index);  // reserve above makes this non-throwing
        }
    } catch (...) {
        for (uint64_t added : inserted) pages_.erase(added);
        return false;
    }
    return true;
}

void GuestMemory::decommit(uint64_t address, size_t length) {
    if (!contains(address, length) || !length) return;
    if ((address - base_) % kPageSize || length % kPageSize) return;
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    std::lock_guard lock(mutex_);
    for (uint64_t index = first;; ++index) {
        pages_.erase(index);
        if (index == last) break;
    }
}

bool GuestMemory::read(uint64_t address, void* destination, size_t length) const {
    if ((!destination && length) || !contains(address, length)) return false;
    if (!length) return true;
    auto* out = static_cast<std::byte*>(destination);
    std::lock_guard lock(mutex_);
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    if (!range_committed(first, last)) return false;
    while (length) {
        const uint64_t offset = address - base_;
        const uint64_t index = offset / kPageSize;
        const size_t in_page = size_t(offset % kPageSize);
        const size_t count = std::min(length, size_t(kPageSize) - in_page);
        const Page* page = find_page(index);
        std::memcpy(out, page->get() + in_page, count);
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
    if (!range_committed(first, last)) return false;
    while (length) {
        const uint64_t offset = address - base_;
        const uint64_t index = offset / kPageSize;
        const size_t in_page = size_t(offset % kPageSize);
        const size_t count = std::min(length, size_t(kPageSize) - in_page);
        Page* page = page_for(index);
        std::memcpy(page->get() + in_page, in, count);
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
    std::lock_guard lock(mutex_);
    const Page* page = find_page(offset / kPageSize);
    return page ? page->get() + in_page : nullptr;
}

bool GuestMemory::zero(uint64_t address, size_t length) {
    if (!contains(address, length)) return false;
    if (!length) return true;
    std::lock_guard lock(mutex_);
    const uint64_t first = (address - base_) / kPageSize;
    const uint64_t last = (address - base_ + uint64_t(length) - 1) / kPageSize;
    if (!range_committed(first, last)) return false;
    while (length) {
        const uint64_t offset = address - base_;
        const uint64_t index = offset / kPageSize;
        const size_t in_page = size_t(offset % kPageSize);
        const size_t count = std::min(length, size_t(kPageSize) - in_page);
        Page* page = page_for(index);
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
