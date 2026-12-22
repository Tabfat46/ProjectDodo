// SIGPROF-based sampling is not available in the browser build. Browser profiling uses DevTools.
#include <nx/runtime.h>

namespace nx {
void cpu_profile_register(const char*) {}
}
