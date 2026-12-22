#include "wasm_guest_memory.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    constexpr uint64_t base = 0x0000000800000000ull;
    constexpr uint64_t page = nx::wasm::GuestMemory::kPageSize;
    nx::wasm::GuestMemory memory(base, 0x0000007ff8000000ull, 3 * page);

    std::array<uint8_t, 8> bytes{};
    assert(!memory.read(base + 0x1234, bytes.data(), bytes.size()));
    assert(memory.resident_bytes() == 0);

    const uint64_t high = base + 0x5100000000ull;
    assert(memory.commit(high, page));
    const uint64_t value = 0x1122334455667788ull;
    assert(memory.write(high, &value, sizeof(value)));
    uint64_t round_trip = 0;
    assert(memory.read(high, &round_trip, sizeof(round_trip)));
    assert(round_trip == value);
    auto* high_pointer = static_cast<uint8_t*>(memory.pointer(high, sizeof(value)));
    assert(high_pointer);
    assert(memory.address(high_pointer) == high);
    assert(memory.address(high_pointer + 3) == high + 3);
    assert(memory.address(nullptr) == 0);

    // A single transfer straddles two guest pages.
    assert(memory.commit(base, 2 * page));
    std::array<uint8_t, 32> pattern{};
    for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = uint8_t(i * 7 + 3);
    const uint64_t boundary = base + page - 11;
    assert(memory.write(boundary, pattern.data(), pattern.size()));
    assert(memory.range_dirty(boundary, pattern.size()));
    memory.clear_dirty(boundary, pattern.size());
    assert(!memory.range_dirty(boundary, pattern.size()));
    auto* writable = static_cast<uint8_t*>(memory.write_pointer(boundary, pattern.size()));
    assert(writable);
    writable[0] = 0xA5;
    assert(memory.range_dirty(boundary, pattern.size()));
    writable[0] = pattern[0];
    std::array<uint8_t, 32> copied{};
    assert(memory.read(boundary, copied.data(), copied.size()));
    assert(copied == pattern);
    auto* contiguous = static_cast<uint8_t*>(memory.pointer(boundary, pattern.size()));
    assert(contiguous);
    assert(std::memcmp(contiguous, pattern.data(), pattern.size()) == 0);

    assert(!memory.read(base - 1, copied.data(), 1));
    assert(!memory.write(UINT64_MAX - 2, pattern.data(), pattern.size()));
    assert(!memory.commit(base + 2 * page, page));  // resident-page budget is full
    assert(memory.resident_bytes() == 3 * page);

    const uint64_t uncommitted = base + 2 * page;
    assert(!memory.read(uncommitted, copied.data(), 1));
    assert(!memory.write(uncommitted, pattern.data(), 1));

    assert(memory.zero(boundary, pattern.size()));
    assert(memory.read(boundary, copied.data(), copied.size()));
    for (auto b : copied) assert(b == 0);

    memory.decommit(base + page, page);
    assert(memory.resident_bytes() == 2 * page);
    assert(!memory.read(boundary, copied.data(), copied.size()));
    assert(!memory.commit(base + page, page));  // retired pages count against the lifetime backing-store budget

    constexpr uint64_t singleton_base = 0x0000001000000000ull;
    assert(nx::wasm::initialize_guest_memory(singleton_base, 4 * page, 2 * page));
    assert(nx::wasm::commit_guest_memory(singleton_base + page, page));
    const uint32_t guest_value = 0xA1B2C3D4u;
    assert(nx::wasm::write_guest_memory(singleton_base + page + 12, &guest_value, sizeof(guest_value)));
    uint32_t guest_round_trip = 0;
    assert(nx::wasm::read_guest_memory(singleton_base + page + 12, &guest_round_trip, sizeof(guest_round_trip)));
    assert(guest_round_trip == guest_value);
    assert(nx::wasm::guest_memory_address(
               nx::wasm::guest_memory_pointer(singleton_base + page + 12, sizeof(guest_value))) ==
           singleton_base + page + 12);
    assert(!nx::wasm::read_guest_memory(singleton_base, &guest_round_trip, sizeof(guest_round_trip)));
    nx::wasm::decommit_guest_memory(singleton_base + page, page);
    assert(!nx::wasm::read_guest_memory(singleton_base + page + 12, &guest_round_trip, sizeof(guest_round_trip)));

    // Vulkan host-visible mappings use a separate guest-address arena, not wasm32 host pointers.
    assert(nx::wasm::initialize_guest_memory(singleton_base, 0x10000000, 8 * page));
    assert(nx::wasm::initialize_guest_memory_arena(singleton_base + 0x1000000, 0x1000000));
    uint64_t mapped = 0;
    assert(nx::wasm::allocate_guest_memory_address(5000, 0x10000, mapped));
    assert(mapped % 0x10000 == 0);
    std::array<uint8_t, 8192> mapped_bytes{};
    mapped_bytes.fill(0xCC);
    assert(nx::wasm::read_guest_memory(mapped, mapped_bytes.data(), mapped_bytes.size()));
    assert(std::all_of(mapped_bytes.begin(), mapped_bytes.end(), [](uint8_t x) { return x == 0; }));
    assert(nx::wasm::write_guest_memory(mapped, pattern.data(), pattern.size()));
    assert(nx::wasm::release_guest_memory_address(mapped));
    uint64_t reused = 0;
    assert(nx::wasm::allocate_guest_memory_address(5000, 0x10000, reused));
    assert(reused == mapped);
    mapped_bytes.fill(0xCC);
    assert(nx::wasm::read_guest_memory(reused, mapped_bytes.data(), mapped_bytes.size()));
    assert(std::all_of(mapped_bytes.begin(), mapped_bytes.end(), [](uint8_t x) { return x == 0; }));
    assert(nx::wasm::release_guest_memory_address(reused));

    // The second page-table level boundary must not alias adjacent guest pages.
    constexpr uint64_t leaf_base = 0x0000002000000000ull;
    nx::wasm::GuestMemory leaf_memory(leaf_base, 0x10000000, 4 * page);
    const uint64_t leaf_left = leaf_base + (nx::wasm::GuestMemory::kLeafPages - 1) * page;
    const uint64_t leaf_right = leaf_left + page;
    assert(leaf_memory.commit(leaf_left, page));
    assert(leaf_memory.commit(leaf_right, page));
    const uint32_t left_value = 0x13579BDFu, right_value = 0x2468ACE0u;
    assert(leaf_memory.write(leaf_left + page - sizeof(left_value), &left_value, sizeof(left_value)));
    assert(leaf_memory.write(leaf_right, &right_value, sizeof(right_value)));
    uint32_t left_copy = 0, right_copy = 0;
    assert(leaf_memory.read(leaf_left + page - sizeof(left_copy), &left_copy, sizeof(left_copy)));
    assert(leaf_memory.read(leaf_right, &right_copy, sizeof(right_copy)));
    assert(left_copy == left_value && right_copy == right_value);
    assert(leaf_memory.pointer(leaf_left + page - 4, 8) == nullptr);
    nx::wasm::GuestMemory leaf_contiguous(leaf_base, 0x10000000, 2 * page);
    assert(leaf_contiguous.commit(leaf_left, 2 * page));
    assert(leaf_contiguous.pointer(leaf_left + page - 4, 8) != nullptr);

    // Independent guest pages can be read/written concurrently without taking a global memory lock.
    constexpr uint64_t concurrent_base = 0x0000003000000000ull;
    nx::wasm::GuestMemory concurrent(concurrent_base, 8 * page, 8 * page);
    assert(concurrent.commit(concurrent_base, 8 * page));
    std::vector<std::thread> workers;
    for (uint32_t worker = 0; worker < 8; ++worker) {
        workers.emplace_back([&, worker] {
            const uint64_t address = concurrent_base + uint64_t(worker) * page;
            for (uint32_t iteration = 0; iteration < 20000; ++iteration) {
                const uint32_t value = (worker << 24) | iteration;
                uint32_t observed = 0;
                assert(concurrent.write(address, &value, sizeof(value)));
                assert(concurrent.read(address, &observed, sizeof(observed)));
                assert(observed == value);
            }
        });
    }
    for (auto& worker : workers) worker.join();

    std::cout << "wasm guest memory: all checks passed (" << memory.resident_bytes()
              << " resident bytes)\n";
}
