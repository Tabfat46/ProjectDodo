// Guest memory as typed objects. Guest addresses are host addresses (nx/cpu.h's ld and st read them as they are), so
// a structure the game or the SDK keeps there is read and written through a struct laid out as it is. Kept out of
// nx/cpu.h, whose text is part of the game library's ABI (CMakeLists.txt, NX_GAME_ABI).
#pragma once

#include <cstddef>
#include <cstdint>

#if !defined(__EMSCRIPTEN__)
static_assert(sizeof(void*) == 8, "guest structures hold 64-bit pointers");
#endif

namespace nx {

#if defined(__EMSCRIPTEN__)
void* wasm_guest_pointer(uint64_t address, size_t size);
#endif

// The object at a guest address (a register, a field read with ld).
// WebAssembly maps small structures through the committed-page backend; native builds use the guest address directly.
template <typename T>
T* as(uint64_t address) {
#if defined(__EMSCRIPTEN__)
    auto* pointer = static_cast<T*>(wasm_guest_pointer(address, sizeof(T)));
    if (!pointer) __builtin_trap();
    return pointer;
#else
    return reinterpret_cast<T*>(address);
#endif
}

// What a vtable symbol (_ZTV...) starts with; an object's vtable pointer is the address right after it
struct VtablePrefix {
    int64_t offset_to_top;
    uint64_t type_info;
};

// What x29 points at: the caller's record and the return address
struct FrameRecord {
    const FrameRecord* previous;
    uint64_t lr;
};

}  // namespace nx
