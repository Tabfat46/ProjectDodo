#include <emscripten.h>
#include <dlfcn.h>

#include <cstdio>
#include <cstring>

namespace {
volatile int status = 0;
char error_message[1024] = {};

void on_module_loaded(void*, void* handle) {
    if (!handle) {
        status = -1;
        return;
    }
    auto abi = reinterpret_cast<const char* (*)()>(dlsym(handle, "nx_game_abi"));
    auto longjmp_fn = dlsym(handle, "nx_game_longjmp");
    auto main_table = static_cast<int*>(dlsym(handle, "nx_module_main"));
    auto sdk_table = static_cast<int*>(dlsym(handle, "nx_module_sdk"));
    if (!abi || !longjmp_fn || !main_table || !sdk_table) {
        status = -2;
        return;
    }
    status = std::strcmp(abi(), "web") == 0 && *main_table == 0x4D41494E && *sdk_table == 0x53444B ? 1 : -3;
}

void on_module_error(void*) {
    const char* message = dlerror();
    std::snprintf(error_message, sizeof(error_message), "%s", message ? message : "unknown error");
    status = -4;
}
}  // namespace

extern "C" int module_smoke_status() {
    return status;
}

extern "C" const char* module_smoke_error() {
    return error_message;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        status = -5;
        return 0;
    }
    emscripten_dlopen(argv[1], RTLD_NOW | RTLD_LOCAL, nullptr, on_module_loaded, on_module_error);
    return 0;
}
