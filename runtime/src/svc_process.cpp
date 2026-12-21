// Process-level SVCs and state that do not touch the scheduler: svcGetInfo, thread core masks, transfer memory
// mappings, and the initial static TLS every thread starts with. kernel.cpp dispatches to these.
#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

#include <nx/game.h>
#include <nx/runtime.h>

#include "kernel.h"
#include "types/svc.h"

#if defined(__EMSCRIPTEN__)
#include "wasm_guest_memory.h"
#endif

namespace nx {

// ---- svcGetInfo -------------------------------------------------------------------------------------------------

uint64_t get_info(uint32_t type, uint32_t handle, uint64_t sub, uint32_t& rc) {
    (void)handle;
    rc = 0;
    switch (type) {
        case 0: return 0xF;                         // AllowedCpuIdBitmask
        case 1: return 0xFFFFFFFFFFFFFFFFull >> 0;  // AllowedThreadPriorityMask
        case 2: return kAliasBase;
        case 3: return kAliasSize;
        case 4: return kHeapBase;
        case 5: return kHeapMax;
        case 6: return 0xCD500000;  // TotalMemoryAvailable (~3.2 GiB, like an application)
        case 7: return heap_size() + 0x4000000;
        case 8: return 0;  // IsCurrentProcessBeingDebugged
        case 9: return 0;  // ResourceLimit handle
        case 10: return 0;  // IdleTickCount
        case 11: return 0x1234567890ABCDEFull ^ sub;  // RandomEntropy
        case 12: return kAddressSpaceBase;
        case 13: return kAddressSpaceSize;
        case 14: return kStackBase;
        case 15: return kStackSize;
        case 16: return game::kInfo.system_resource_size;  // SystemResourceSizeTotal
        case 17: return 0;
        case 18: return game::kInfo.program_id;  // ProgramId
        case 20: {  // UserExceptionContextAddress: a page of ours (SDK 16 keeps its dying-message region at +0x1C0)
            static uint64_t ctx = kernel_alloc(0x1000);
            return ctx;
        }
        case 21: return 0xCD500000;
        case 22: return heap_size() + 0x4000000;
        case 23: return 1;  // IsApplication
        case 24: return 512;  // FreeThreadCount (SDK 20)
        case 26: return 1;  // IsSvcPermitted
        case 27: return 0;  // IoRegionHint
        case 28: return 0;  // AliasRegionExtraSize (firmware 18+; nn::os VammManager asks on SDK 20): none
        case 0xF0000002: return 0;  // ThreadTickCount
        default:
            log("svcGetInfo: unknown type %u sub %llu", type, (unsigned long long)sub);
            rc = 0xF001;
            return 0;
    }
}

// ---- svcSetThreadCoreMask ---------------------------------------------------------------------------------------

// (handle, ideal core, affinity mask): the core a thread then reports with svcGetCurrentProcessorNumber. Engines
// keep one job queue per core and pick theirs that way (Wonder's workers never saw their jobs while every thread
// reported core 0).
uint32_t set_thread_core_mask(uint32_t handle, int32_t ideal, uint64_t mask) {
    auto t = std::dynamic_pointer_cast<KThread>(handle_get(handle));
    if (!t || ideal == -3) return 0;  // -3: keep the ideal core
    if (ideal == -2) ideal = 0;       // the process's default core (main.npdm)
    if (ideal < 0 || !((mask >> ideal) & 1))
        for (int k = 0; k < 4; k++)
            if ((mask >> k) & 1) {
                ideal = k;
                break;
            }
    if (ideal >= 0) t->core = ideal;
    return 0;
}

// ---- transfer memory --------------------------------------------------------------------------------------------

// MapTransferMemory(handle, addr, size, perm): the owner cannot touch the memory while it is mapped, so a copy
// behaves the same (SDK 16's in-process audio renderer maps its work buffer this way).
uint32_t map_transfer_memory(uint32_t handle, uint64_t addr, uint64_t size) {
    auto tm = std::dynamic_pointer_cast<KTransferMemory>(handle_get(handle));
    if (!tm) return 0xE401;
    if (!commit(addr, size)) return 0xEA01;
    const size_t count = static_cast<size_t>(std::min(size, tm->size));
#if defined(__EMSCRIPTEN__)
    std::vector<uint8_t> copy(count);
    if (!wasm::read_guest_memory(tm->addr, copy.data(), count) ||
        !wasm::write_guest_memory(addr, copy.data(), count)) return 0xEA01;
#else
    std::memcpy(reinterpret_cast<void*>(addr), reinterpret_cast<void*>(tm->addr), count);
#endif
    vm_set(addr, size, kMemAlias, 3);
    return 0;
}

// UnmapTransferMemory(handle, addr, size): the contents go back to the owner.
uint32_t unmap_transfer_memory(uint32_t handle, uint64_t addr, uint64_t size) {
    auto tm = std::dynamic_pointer_cast<KTransferMemory>(handle_get(handle));
    if (tm) {
        const size_t count = static_cast<size_t>(std::min(size, tm->size));
#if defined(__EMSCRIPTEN__)
        std::vector<uint8_t> copy(count);
        if (!wasm::read_guest_memory(addr, copy.data(), count) ||
            !wasm::write_guest_memory(tm->addr, copy.data(), count)) return 0xEA01;
#else
        std::memcpy(reinterpret_cast<void*>(tm->addr), reinterpret_cast<void*>(addr), count);
#endif
    }
    decommit(addr, size);
    vm_set(addr, size, kMemFree, 0);
    return 0;
}

// ---- static TLS -------------------------------------------------------------------------------------------------

namespace {
std::vector<uint8_t> g_tls_template;
}

void set_tls_template(uint64_t start, uint64_t end) {
#if defined(__EMSCRIPTEN__)
    if (end < start || end - start > std::numeric_limits<size_t>::max()) fatal("invalid guest TLS template range");
    g_tls_template.resize(static_cast<size_t>(end - start));
    if (!wasm::read_guest_memory(start, g_tls_template.data(), g_tls_template.size()))
        fatal("cannot read guest TLS template");
#else
    g_tls_template.assign(reinterpret_cast<const uint8_t*>(start), reinterpret_cast<const uint8_t*>(end));
#endif
}

void init_tls_block(uint64_t block) {
    if (g_tls_template.empty()) return;
#if defined(__EMSCRIPTEN__)
    if (!wasm::write_guest_memory(block + sizeof(ThreadControlBlock), g_tls_template.data(), g_tls_template.size()))
        fatal("cannot write guest TLS block");
#else
    std::memcpy(reinterpret_cast<void*>(block + sizeof(ThreadControlBlock)), g_tls_template.data(),
                g_tls_template.size());
#endif
}

}  // namespace nx
