#include <emscripten.h>
#include <dlfcn.h>

#include <cstdio>

namespace {
volatile int status = 0;

void on_module_loaded(void*, void* handle) {
    if (!handle) {
        status = -1;
        return;
    }
    auto function = reinterpret_cast<int (*)()>(dlsym(handle, "projectdodo_side_module_smoke"));
    if (!function) {
        status = -2;
        return;
    }
    status = function() == 0xD0D0 ? 1 : -3;
}

void on_module_error(void*) {
    const char* message = dlerror();
    std::printf("side-module load failed: %s\n", message ? message : "unknown error");
    status = -4;
}
}  // namespace

extern "C" int module_smoke_status() {
    return status;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        status = -5;
        return 0;
    }
    emscripten_dlopen(argv[1], RTLD_NOW | RTLD_LOCAL, nullptr, on_module_loaded, on_module_error);
    return 0;
}
