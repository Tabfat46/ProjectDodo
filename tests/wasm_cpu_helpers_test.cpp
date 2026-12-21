#include <nx/cpu.h>

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>

namespace nx {
bool wasm_guest_read(uint64_t address, void* destination, size_t size) {
    std::memcpy(destination, reinterpret_cast<const void*>(address), size);
    return true;
}
bool wasm_guest_write(uint64_t address, const void* source, size_t size) {
    std::memcpy(reinterpret_cast<void*>(address), source, size);
    return true;
}
void* wasm_guest_pointer(uint64_t address, size_t) {
    return reinterpret_cast<void*>(address);
}
void* wasm_guest_write_pointer(uint64_t address, size_t) {
    return reinterpret_cast<void*>(address);
}
}  // namespace nx

int main() {
    alignas(16) uint64_t words[4]{};
    const uint64_t address = reinterpret_cast<uintptr_t>(words);

    nx::st<uint64_t>(address + 16, 0x8877665544332211ull);
    assert(nx::ld<uint64_t>(address + 16) == 0x8877665544332211ull);

    assert(nx::atomic_fetch_add<uint64_t>(address, 7) == 0);
    assert(words[0] == 7);
    assert(nx::atomic_fetch_and<uint64_t>(address, 3) == 7);
    assert(words[0] == 3);
    assert(nx::atomic_fetch_xor<uint64_t>(address, 1) == 3);
    assert(words[0] == 2);
    assert(nx::atomic_fetch_or<uint64_t>(address, 8) == 2);
    assert(words[0] == 10);
    assert(nx::atomic_exchange<uint64_t>(address, 20) == 10);
    assert(words[0] == 20);

    uint64_t expected = 20;
    assert(nx::atomic_compare_exchange<uint64_t>(address, expected, 30));
    assert(words[0] == 30);
    expected = 20;
    assert(!nx::atomic_compare_exchange<uint64_t>(address, expected, 40));
    assert(expected == 30 && words[0] == 30);

    words[1] = 5;
    assert((nx::amo_minmax_addr<uint64_t, false, true>(address + 8, 9) == 5));
    assert(words[1] == 9);
    assert((nx::amo_minmax_addr<uint64_t, false, false>(address + 8, 3) == 9));
    assert(words[1] == 3);

    nx::CPU cpu{};
    assert(nx::ldxr<uint64_t>(cpu, address) == 30);
    assert(nx::stxr<uint64_t>(cpu, address, 31) == 0);
    assert(words[0] == 31);
    uint64_t high = 0;
    nx::ldxp<uint64_t>(cpu, address, expected, high);
    assert(expected == 31 && high == 3);
    assert(nx::stxp<uint64_t>(cpu, address, 41, 42) == 0);
    assert(words[0] == 41 && words[1] == 42);

    std::cout << "wasm CPU atomic helpers: all checks passed\n";
}
