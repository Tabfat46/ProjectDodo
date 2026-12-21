#include "wasm_guest_memory.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>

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

    // A single transfer straddles two guest pages.
    assert(memory.commit(base, 2 * page));
    std::array<uint8_t, 32> pattern{};
    for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = uint8_t(i * 7 + 3);
    const uint64_t boundary = base + page - 11;
    assert(memory.write(boundary, pattern.data(), pattern.size()));
    std::array<uint8_t, 32> copied{};
    assert(memory.read(boundary, copied.data(), copied.size()));
    assert(copied == pattern);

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

    constexpr uint64_t singleton_base = 0x0000001000000000ull;
    assert(nx::wasm::initialize_guest_memory(singleton_base, 4 * page, 2 * page));
    assert(nx::wasm::commit_guest_memory(singleton_base + page, page));
    const uint32_t guest_value = 0xA1B2C3D4u;
    assert(nx::wasm::write_guest_memory(singleton_base + page + 12, &guest_value, sizeof(guest_value)));
    uint32_t guest_round_trip = 0;
    assert(nx::wasm::read_guest_memory(singleton_base + page + 12, &guest_round_trip, sizeof(guest_round_trip)));
    assert(guest_round_trip == guest_value);
    assert(!nx::wasm::read_guest_memory(singleton_base, &guest_round_trip, sizeof(guest_round_trip)));
    nx::wasm::decommit_guest_memory(singleton_base + page, page);
    assert(!nx::wasm::read_guest_memory(singleton_base + page + 12, &guest_round_trip, sizeof(guest_round_trip)));

    std::cout << "wasm guest memory: all checks passed (" << memory.resident_bytes()
              << " resident bytes)\n";
}
