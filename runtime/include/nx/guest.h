// Guest memory as typed objects. Guest addresses are host addresses (nx/cpu.h's ld and st read them as they are), so
// a structure the game or the SDK keeps there is read and written through a struct laid out as it is. Kept out of
// nx/cpu.h, whose text is part of the game library's ABI (CMakeLists.txt, NX_GAME_ABI).
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#if !defined(__EMSCRIPTEN__)
static_assert(sizeof(void*) == 8, "guest structures hold 64-bit pointers");
#endif

namespace nx {

#if defined(__EMSCRIPTEN__)
void* wasm_guest_pointer(uint64_t address, size_t size);
uint64_t wasm_guest_address(const void* pointer);
#endif

// The object at a guest address (a register, a field read with ld).
// WebAssembly maps small structures through the committed-page backend; native builds use the guest address directly.
template <typename T>
T* as(uint64_t address) {
#if defined(__EMSCRIPTEN__)
    if constexpr (std::is_void_v<std::remove_cv_t<T>>) {
        void* pointer = wasm_guest_pointer(address, 1);
        if (!pointer) __builtin_trap();
        return static_cast<T*>(pointer);
    } else {
        auto* pointer = static_cast<T*>(wasm_guest_pointer(address, sizeof(T)));
        if (!pointer) __builtin_trap();
        return pointer;
    }
#else
    return reinterpret_cast<T*>(address);
#endif
}

// A byte span in guest memory, including ranges whose length is known only by the caller.
inline void* as_bytes(uint64_t address, size_t size) {
#if defined(__EMSCRIPTEN__)
    void* pointer = wasm_guest_pointer(address, size);
    if (!pointer) __builtin_trap();
    return pointer;
#else
    (void)size;
    return reinterpret_cast<void*>(address);
#endif
}

// A pointer stored inside guest memory is always a 64-bit guest address, even in a wasm32 host.
template <typename T>
struct GuestPtr {
    uint64_t address = 0;
    constexpr GuestPtr() = default;
    constexpr GuestPtr(uint64_t guest_address) : address(guest_address) {}
    constexpr GuestPtr(std::nullptr_t) : address(0) {}
#if defined(__EMSCRIPTEN__)
    GuestPtr(T* host_pointer) : address(wasm_guest_address(host_pointer)) {}
    GuestPtr& operator=(T* host_pointer) { address = wasm_guest_address(host_pointer); return *this; }
#else
    // Native guest pages are mapped at their guest virtual addresses, so a host pointer is also a guest address.
    template <typename U>
    GuestPtr(U* host_pointer) : address(reinterpret_cast<uintptr_t>(host_pointer)) {}
    GuestPtr& operator=(T* host_pointer) { address = reinterpret_cast<uintptr_t>(host_pointer); return *this; }
#endif
    GuestPtr& operator=(std::nullptr_t) { address = 0; return *this; }
    T* get() const {
        if (!address) return nullptr;
        if constexpr (std::is_void_v<std::remove_cv_t<T>>) {
#if defined(__EMSCRIPTEN__)
            return static_cast<T*>(wasm_guest_pointer(address, 1));
#else
            return reinterpret_cast<T*>(address);
#endif
        } else {
            return as<T>(address);
        }
    }
    operator T*() const { return get(); }
    template <typename U>
        requires(std::is_void_v<std::remove_cv_t<T>> && std::is_convertible_v<T*, U*>)
    explicit operator U*() const { return static_cast<U*>(get()); }
    T* operator->() const { return get(); }
    explicit operator uint64_t() const { return address; }
    explicit operator bool() const { return address != 0; }
};
static_assert(sizeof(GuestPtr<void>) == sizeof(uint64_t));

#if defined(__EMSCRIPTEN__)
template <typename T>
using GuestPointer = GuestPtr<T>;
#else
template <typename T>
using GuestPointer = T*;
#endif

// What a vtable symbol (_ZTV...) starts with; an object's vtable pointer is the address right after it
struct VtablePrefix {
    int64_t offset_to_top;
    uint64_t type_info;
};

// What x29 points at: the caller's record and the return address
struct FrameRecord {
    GuestPtr<const FrameRecord> previous;
    uint64_t lr;
};

}  // namespace nx
