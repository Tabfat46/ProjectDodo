#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace nx::wasm {

// Sparse backing-store building block for a future wasm32 runtime. Guest addresses
// remain 64-bit values; only resident 64 KiB pages consume WebAssembly linear memory.
// This is not yet wired into nx::CPU or the platform runtime.
class GuestMemory {
public:
    static constexpr uint64_t kPageSize = 64 * 1024;

    GuestMemory(uint64_t base, uint64_t size, uint64_t resident_limit);
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    bool read(uint64_t address, void* destination, size_t size) const;
    bool write(uint64_t address, const void* source, size_t size);
    bool zero(uint64_t address, size_t size);
    bool contains(uint64_t address, size_t size = 1) const;
    uint64_t resident_bytes() const;

private:
    using Page = std::unique_ptr<std::byte[]>;
    Page* page_for(uint64_t page_index);
    const Page* find_page(uint64_t page_index) const;

    const uint64_t base_;
    const uint64_t size_;
    const uint64_t resident_limit_;
    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, Page> pages_;
};

}  // namespace nx::wasm
