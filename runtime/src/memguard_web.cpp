// The browser build has a fixed WebAssembly maximum-memory limit; /proc-based resident-memory sampling is unavailable.
#include <cstdint>
#include <nx/runtime.h>

#include "platform.h"

namespace nx::plat {

void start_memory_guard() {
    log("memory: browser WebAssembly heap is bounded by the configured MAXIMUM_MEMORY");
}

uint64_t memguard_overlap_ns(uint64_t, uint64_t) { return 0; }

}  // namespace nx::plat
