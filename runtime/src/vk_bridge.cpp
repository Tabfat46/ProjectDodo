// Hand-written Vulkan bridges: loader, proc-address lookups (they hand out guest-callable thunks), instance and
// device creation (extension filtering), the Switch surface (VK_NN_vi_surface -> VK_KHR_win32_surface), physical
// device order (discrete GPU first) and debug callbacks (guest function pointers the host must never call).
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <atomic>
#include <chrono>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nx/game.h>

#include "vk_bridge_shared.h"
#include "vk_present.h"

#if defined(__EMSCRIPTEN__)
#include "vk_webgpu_driver.h"
#include "vk_guest_structs.h"
#endif

namespace nx {
}

namespace nx::vk {

namespace {

PFN_vkGetInstanceProcAddr host_gipa = nullptr;
PFN_vkCreateInstance host_create_instance = nullptr;
PFN_vkEnumerateInstanceExtensionProperties host_enum_inst_ext = nullptr;
PFN_vkEnumerateInstanceLayerProperties host_enum_inst_layers = nullptr;
PFN_vkDestroyInstance host_destroy_instance = nullptr;
PFN_vkCreateDevice host_create_device = nullptr;
PFN_vkGetDeviceProcAddr host_gdpa = nullptr;
PFN_vkEnumeratePhysicalDevices host_enum_phys = nullptr;
VkInstance g_instance = VK_NULL_HANDLE;
VkPhysicalDevice g_physical = VK_NULL_HANDLE;

const std::unordered_set<std::string> kSpecial = {
    "vkGetInstanceProcAddr", "vkGetDeviceProcAddr", "vkCreateInstance", "vkEnumerateInstanceExtensionProperties",
    "vkEnumerateInstanceLayerProperties", "vkCreateDevice", "vkCreateViSurfaceNN", "vkCreateDebugUtilsMessengerEXT",
    "vkCreateDebugReportCallbackEXT", "vkDestroyInstance", "vkEnumeratePhysicalDevices",
    "vkDestroyDebugUtilsMessengerEXT", "vkDestroyDebugReportCallbackEXT", "vkGetPhysicalDeviceQueueFamilyProperties",
    "vkGetPhysicalDeviceQueueFamilyProperties2", "vkGetPhysicalDeviceQueueFamilyProperties2KHR", "vkQueuePresentKHR", "vkGetDeviceQueue", "vkCreateSwapchainKHR",
    "vkAcquireNextImageKHR", "vkGetSwapchainImagesKHR", "vkDestroySwapchainKHR", "vkWaitForFences",
    "vkGetPhysicalDeviceSurfaceSupportKHR", "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", "vkGetPhysicalDeviceSurfaceFormatsKHR", "vkGetPhysicalDeviceSurfacePresentModesKHR", "vkDestroySurfaceKHR",
};

void load_loader() {
    if (host_gipa) return;
    host_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(plat::vulkan_get_instance_proc_addr());
    if (!host_gipa) fatal("no Vulkan loader");
    host_create_instance = reinterpret_cast<PFN_vkCreateInstance>(host_gipa(nullptr, "vkCreateInstance"));
    host_enum_inst_ext = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        host_gipa(nullptr, "vkEnumerateInstanceExtensionProperties"));
    host_enum_inst_layers = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
        host_gipa(nullptr, "vkEnumerateInstanceLayerProperties"));
    // Global commands of the generated table.
    for (size_t k = 0; k < g_entry_count; k++) *g_entries[k].pfn = host_gipa(nullptr, g_entries[k].name);
}

void load_instance(VkInstance inst) {
    for (size_t k = 0; k < g_entry_count; k++)
        if (auto p = host_gipa(inst, g_entries[k].name)) *g_entries[k].pfn = p;
    host_destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(host_gipa(inst, "vkDestroyInstance"));
    host_create_device = reinterpret_cast<PFN_vkCreateDevice>(host_gipa(inst, "vkCreateDevice"));
    host_gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(host_gipa(inst, "vkGetDeviceProcAddr"));
    host_enum_phys = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(host_gipa(inst, "vkEnumeratePhysicalDevices"));
}

std::string guest_str(uint64_t p) {
    if (!p) return {};
#if defined(__EMSCRIPTEN__)
    std::string result;
    std::array<char, 256> buffer{};
    for (uint64_t offset = 0;;) {
        const size_t count = std::min<size_t>(buffer.size(), 0x1000 - size_t((p + offset) & 0xFFF));
        if (!wasm::read_guest_memory(p + offset, buffer.data(), count)) fatal("Vulkan guest string points to uncommitted memory");
        const void* end = std::memchr(buffer.data(), 0, count);
        if (end) {
            result.append(buffer.data(), static_cast<const char*>(end) - buffer.data());
            return result;
        }
        result.append(buffer.data(), count);
        offset += count;
    }
#else
    return std::string(reinterpret_cast<const char*>(p));
#endif
}

#if defined(__EMSCRIPTEN__)
std::vector<std::string> guest_string_array(uint64_t address, uint32_t count) {
    std::vector<std::string> result;
    result.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t string_address = 0;
        if (!wasm::read_guest_memory(address + uint64_t(i) * sizeof(uint64_t), &string_address, sizeof(string_address)))
            fatal("Vulkan guest string-pointer array is not committed memory");
        result.push_back(guest_str(string_address));
    }
    return result;
}
#endif

// Guest-callable address for a command we bridge, or 0.
uint64_t proc_address(const std::string& name, bool host_has) {
    if (kSpecial.count(name) || (host_has && hle_lookup(name.c_str()))) return hle_address(name.c_str());
    return 0;
}

// ---- instance -------------------------------------------------------------------------------------------------

void w_vkGetInstanceProcAddr(CPU& c) {
    load_loader();
    std::string name = guest_str(c.x[1]);
    VkInstance inst = arg<VkInstance>(c.x[0]);
    bool host_has = host_gipa(inst ? inst : g_instance, name.c_str()) != nullptr;
    c.x[0] = proc_address(name, host_has);
    if (g_trace || !c.x[0]) log("vkGetInstanceProcAddr(%s) -> %s", name.c_str(), c.x[0] ? "bridged" : "null");
}

void w_vkGetDeviceProcAddr(CPU& c) {
    std::string name = guest_str(c.x[1]);
    bool host_has = host_gdpa && host_gdpa(arg<VkDevice>(c.x[0]), name.c_str()) != nullptr;
    c.x[0] = proc_address(name, host_has);
    if (g_trace || !c.x[0]) log("vkGetDeviceProcAddr(%s) -> %s", name.c_str(), c.x[0] ? "bridged" : "null");
}

void w_vkEnumerateInstanceExtensionProperties(CPU& c) {  // (layer, uint32_t* count, props*)
    load_loader();
    uint32_t n = 0;
    host_enum_inst_ext(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> all(n);
    host_enum_inst_ext(nullptr, &n, all.data());
    all.resize(n);
    VkExtensionProperties vi{};
    std::strcpy(vi.extensionName, VK_NN_VI_SURFACE_EXTENSION_NAME);
    vi.specVersion = 1;
    all.push_back(vi);  // the game asks for the Switch surface; we provide it on top of win32
    c.x[0] = ret_u64(bridge::enumerate(all, c.x[1], c.x[2]));
}

void w_vkEnumerateInstanceLayerProperties(CPU& c) {
    load_loader();
    st<uint32_t>(c.x[0], 0);  // the game runs without layers; validation is added by the host side on request
    c.x[0] = VK_SUCCESS;
}

void w_vkCreateInstance(CPU& c) {  // (const VkInstanceCreateInfo*, alloc, VkInstance*)
    load_loader();
    game::renderer_start();
    VkInstanceCreateInfo ci{};
#if defined(__EMSCRIPTEN__)
    GuestVkInstanceCreateInfo guest_ci{};
    if (!wasm::read_guest_memory(c.x[0], &guest_ci, sizeof(guest_ci)))
        fatal("VkInstanceCreateInfo is not committed guest memory");
    VkApplicationInfo app{};
    std::string app_name, engine_name;
    if (guest_ci.pApplicationInfo) {
        GuestVkApplicationInfo guest_app{};
        if (!wasm::read_guest_memory(guest_ci.pApplicationInfo, &guest_app, sizeof(guest_app)))
            fatal("VkApplicationInfo is not committed guest memory");
        app.sType = guest_app.sType;
        app.pNext = nullptr;
        app_name = guest_str(guest_app.pApplicationName);
        engine_name = guest_str(guest_app.pEngineName);
        app.pApplicationName = app_name.empty() ? nullptr : app_name.c_str();
        app.applicationVersion = guest_app.applicationVersion;
        app.pEngineName = engine_name.empty() ? nullptr : engine_name.c_str();
        app.engineVersion = guest_app.engineVersion;
        app.apiVersion = guest_app.apiVersion;
        ci.pApplicationInfo = &app;
    }
    ci.sType = guest_ci.sType;
    ci.pNext = nullptr;  // guest callback chains are never passed to the browser driver
    ci.flags = guest_ci.flags;
    auto requested_extensions = guest_string_array(guest_ci.ppEnabledExtensionNames, guest_ci.enabledExtensionCount);
#else
    ci = *reinterpret_cast<const VkInstanceCreateInfo*>(c.x[0]);
    std::vector<std::string> requested_extensions;
    requested_extensions.reserve(ci.enabledExtensionCount);
    for (uint32_t i = 0; i < ci.enabledExtensionCount; ++i) requested_extensions.emplace_back(ci.ppEnabledExtensionNames[i]);
#endif
    uint32_t nhave = 0;
    host_enum_inst_ext(nullptr, &nhave, nullptr);
    std::vector<VkExtensionProperties> have(nhave);
    host_enum_inst_ext(nullptr, &nhave, have.data());
    auto host_has = [&](const char* e) {
        return std::any_of(have.begin(), have.end(), [&](const VkExtensionProperties& h) { return std::strcmp(h.extensionName, e) == 0; });
    };
    std::vector<const char*> exts;
    for (const auto& name : requested_extensions) {
        const char* e = name.c_str();
        bool ok = std::strcmp(e, VK_NN_VI_SURFACE_EXTENSION_NAME) != 0 && host_has(e);
        log("vkCreateInstance: game wants %s%s", e, ok ? "" : " (not on this host, dropped)");
        if (ok) exts.push_back(e);
    }
    auto add = [&](const char* e) {
        if (std::none_of(exts.begin(), exts.end(), [&](const char* x) { return std::strcmp(x, e) == 0; })) exts.push_back(e);
    };
    add(VK_KHR_SURFACE_EXTENSION_NAME);
    add(plat::vulkan_surface_extension());
    std::vector<const char*> layers;
    if (const char* v = std::getenv("NX_VK_VALIDATION"); v && *v == '1') layers.push_back("VK_LAYER_KHRONOS_validation");
    ci.enabledExtensionCount = uint32_t(exts.size());
    ci.ppEnabledExtensionNames = exts.data();
    ci.enabledLayerCount = uint32_t(layers.size());
    ci.ppEnabledLayerNames = layers.data();
    ci.pNext = nullptr;
    static VkDebugUtilsMessengerCreateInfoEXT dbg{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    if (!layers.empty()) {
        add(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        ci.enabledExtensionCount = uint32_t(exts.size());
        ci.ppEnabledExtensionNames = exts.data();
        dbg.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dbg.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dbg.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                 const VkDebugUtilsMessengerCallbackDataEXT* d, void*) -> VkBool32 {
            log("[vk] %s", d->pMessage);
            return VK_FALSE;
        };
        ci.pNext = &dbg;
    }
    VkInstance inst = VK_NULL_HANDLE;
    VkResult r = host_create_instance(&ci, nullptr, &inst);
    log("vkCreateInstance -> %d (%zu extensions, %zu layers)", r, exts.size(), layers.size());
    if (r == VK_SUCCESS) {
        g_instance = inst;
        load_instance(inst);
        st<uint64_t>(c.x[2], reinterpret_cast<uint64_t>(inst));
    }
    c.x[0] = ret_u64(r);
}

void w_vkDestroyInstance(CPU& c) {
    if (host_destroy_instance) host_destroy_instance(arg<VkInstance>(c.x[0]), nullptr);
}

void w_vkEnumeratePhysicalDevices(CPU& c) {  // (instance, uint32_t* count, VkPhysicalDevice*)
    VkInstance inst = arg<VkInstance>(c.x[0]);
    uint32_t n = 0;
    host_enum_phys(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> all(n);
    host_enum_phys(inst, &n, all.data());
    // Discrete GPUs first: the game takes the first device, like the single GPU of a Switch.
    std::stable_sort(all.begin(), all.end(), [](VkPhysicalDevice a, VkPhysicalDevice b) {
        VkPhysicalDeviceProperties pa, pb;
        p_vkGetPhysicalDeviceProperties(a, &pa);
        p_vkGetPhysicalDeviceProperties(b, &pb);
        return (pa.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) > (pb.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    });
    // Only one: a Switch has one GPU, and The Forge's Switch path leaves per-GPU arrays unset for the others.
    if (all.size() > 1) all.resize(1);
    if (!all.empty()) {
        g_physical = all[0];
        VkPhysicalDeviceProperties p;
        p_vkGetPhysicalDeviceProperties(all[0], &p);
        log("vk: using %s (api %u.%u.%u)", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
            VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
    }
    c.x[0] = ret_u64(bridge::enumerate(all, c.x[1], c.x[2]));
}

// The Forge's Switch build keeps queue create infos in a 4-entry array; desktop GPUs expose more families
// (video decode/encode, optical flow). Report the first three: indices stay valid, family 0 does everything.
constexpr uint32_t kMaxQueueFamilies = 3;

void w_vkGetPhysicalDeviceQueueFamilyProperties(CPU& c) {  // (physical, uint32_t* count, props*)
    uint32_t n = 0;
    p_vkGetPhysicalDeviceQueueFamilyProperties(arg<VkPhysicalDevice>(c.x[0]), &n, nullptr);
    std::vector<VkQueueFamilyProperties> all(n);
    p_vkGetPhysicalDeviceQueueFamilyProperties(arg<VkPhysicalDevice>(c.x[0]), &n, all.data());
    all.resize(std::min(n, kMaxQueueFamilies));
    bridge::enumerate(all, c.x[1], c.x[2]);
}

void w_vkGetPhysicalDeviceQueueFamilyProperties2(CPU& c) {  // (physical, uint32_t* count, VkQueueFamilyProperties2*)
    uint32_t n = 0;
    p_vkGetPhysicalDeviceQueueFamilyProperties2(arg<VkPhysicalDevice>(c.x[0]), &n, nullptr);
    uint32_t want = ld<uint32_t>(c.x[1]);
    n = std::min(n, kMaxQueueFamilies);
    if (!c.x[2]) {
        st<uint32_t>(c.x[1], n);
        return;
    }
    uint32_t w = std::min(want, n);
#if defined(__EMSCRIPTEN__)
    std::vector<GuestVkQueueFamilyProperties2> guest(w);
    if (w && !wasm::read_guest_memory(c.x[2], guest.data(), guest.size() * sizeof(guest[0])))
        fatal("VkQueueFamilyProperties2 output array is not committed guest memory");
    std::vector<VkQueueFamilyProperties2> host(w);
    for (uint32_t i = 0; i < w; ++i) {
        host[i].sType = guest[i].sType;
        host[i].pNext = nullptr;
    }
    p_vkGetPhysicalDeviceQueueFamilyProperties2(arg<VkPhysicalDevice>(c.x[0]), &w, host.data());
    for (uint32_t i = 0; i < w; ++i) guest[i].queueFamilyProperties = host[i].queueFamilyProperties;
    if (w && !wasm::write_guest_memory(c.x[2], guest.data(), size_t(w) * sizeof(guest[0])))
        fatal("VkQueueFamilyProperties2 output array could not be written");
#else
    p_vkGetPhysicalDeviceQueueFamilyProperties2(arg<VkPhysicalDevice>(c.x[0]), &w,
                                                reinterpret_cast<VkQueueFamilyProperties2*>(c.x[2]));
#endif
    st<uint32_t>(c.x[1], w);
}

void w_vkGetPhysicalDeviceQueueFamilyProperties2KHR(CPU& c) {
    w_vkGetPhysicalDeviceQueueFamilyProperties2(c);
}

void w_vkGetDeviceQueue(CPU& c) {
    VkQueue queue = VK_NULL_HANDLE;
    p_vkGetDeviceQueue(arg<VkDevice>(c.x[0]), arg<uint32_t>(c.x[1]), arg<uint32_t>(c.x[2]), &queue);
#if defined(__EMSCRIPTEN__)
    const uint64_t guest_handle = reinterpret_cast<uint64_t>(queue);
    if (!wasm::write_guest_memory(c.x[3], &guest_handle, sizeof(guest_handle)))
        fatal("vkGetDeviceQueue output handle is not committed guest memory");
#else
    *arg<VkQueue*>(c.x[3]) = queue;
#endif
}

// ---- device ---------------------------------------------------------------------------------------------------

void w_vkCreateDevice(CPU& c) {  // (physical, const VkDeviceCreateInfo*, alloc, VkDevice*)
    VkPhysicalDevice pd = arg<VkPhysicalDevice>(c.x[0]);
    VkDeviceCreateInfo ci{};
    std::vector<VkDeviceQueueCreateInfo> queue_infos;
    std::vector<std::vector<float>> queue_priorities;
    VkPhysicalDeviceFeatures enabled_features{};
#if defined(__EMSCRIPTEN__)
    GuestVkDeviceCreateInfo guest_ci{};
    if (!wasm::read_guest_memory(c.x[1], &guest_ci, sizeof(guest_ci)))
        fatal("VkDeviceCreateInfo is not committed guest memory");
    ci.sType = guest_ci.sType;
    ci.pNext = nullptr;  // feature chains are translated separately when supported
    ci.flags = guest_ci.flags;
    queue_infos.resize(guest_ci.queueCreateInfoCount);
    queue_priorities.resize(guest_ci.queueCreateInfoCount);
    for (uint32_t i = 0; i < guest_ci.queueCreateInfoCount; ++i) {
        GuestVkDeviceQueueCreateInfo guest_queue{};
        if (!wasm::read_guest_memory(guest_ci.pQueueCreateInfos + uint64_t(i) * sizeof(guest_queue),
                                     &guest_queue, sizeof(guest_queue)))
            fatal("VkDeviceQueueCreateInfo array is not committed guest memory");
        auto& host_queue = queue_infos[i];
        host_queue.sType = guest_queue.sType;
        host_queue.pNext = nullptr;
        host_queue.flags = guest_queue.flags;
        host_queue.queueFamilyIndex = guest_queue.queueFamilyIndex;
        host_queue.queueCount = guest_queue.queueCount;
        queue_priorities[i].resize(guest_queue.queueCount);
        if (guest_queue.queueCount && !wasm::read_guest_memory(guest_queue.pQueuePriorities,
                queue_priorities[i].data(), queue_priorities[i].size() * sizeof(float)))
            fatal("VkDeviceQueueCreateInfo priorities are not committed guest memory");
        host_queue.pQueuePriorities = queue_priorities[i].empty() ? nullptr : queue_priorities[i].data();
    }
    ci.queueCreateInfoCount = static_cast<uint32_t>(queue_infos.size());
    ci.pQueueCreateInfos = queue_infos.empty() ? nullptr : queue_infos.data();
    if (guest_ci.pEnabledFeatures) {
        if (!wasm::read_guest_memory(guest_ci.pEnabledFeatures, &enabled_features, sizeof(enabled_features)))
            fatal("VkPhysicalDeviceFeatures is not committed guest memory");
        ci.pEnabledFeatures = &enabled_features;
    }
    auto requested_extensions = guest_string_array(guest_ci.ppEnabledExtensionNames, guest_ci.enabledExtensionCount);
#else
    ci = *reinterpret_cast<const VkDeviceCreateInfo*>(c.x[1]);
    std::vector<std::string> requested_extensions;
    requested_extensions.reserve(ci.enabledExtensionCount);
    for (uint32_t i = 0; i < ci.enabledExtensionCount; ++i) requested_extensions.emplace_back(ci.ppEnabledExtensionNames[i]);
#endif
    uint32_t n = 0;
    p_vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> have(n);
    p_vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, have.data());
    std::vector<const char*> exts;
    for (const auto& name : requested_extensions) {
        const char* e = name.c_str();
        bool ok = std::any_of(have.begin(), have.end(), [&](const VkExtensionProperties& h) { return std::strcmp(h.extensionName, e) == 0; });
        log("vkCreateDevice: game wants %s%s", e, ok ? "" : " (not on this GPU, dropped)");
        if (ok) exts.push_back(e);
    }
    ci.enabledExtensionCount = uint32_t(exts.size());
    ci.ppEnabledExtensionNames = exts.data();
    ci.enabledLayerCount = 0;
    ci.ppEnabledLayerNames = nullptr;
    VkDevice dev = VK_NULL_HANDLE;
    VkResult r = host_create_device(pd, &ci, nullptr, &dev);
    log("vkCreateDevice -> %d", r);
    if (r == VK_SUCCESS) st<uint64_t>(c.x[3], reinterpret_cast<uint64_t>(dev));
    c.x[0] = ret_u64(r);
}

// ---- surface and debug ----------------------------------------------------------------------------------------

// The OS can take the window away (Android: home, app switcher, screen lock) and hand out a new one; the Switch
// never loses its screen, so the game keeps its surface and swapchain for good. The handles it holds stay the
// same (the first host handles, used as names from then on) and the host surface and swapchain behind them are
// replaced when the window changes or the driver says they are lost.
struct SurfaceInfo {
    VkInstance instance;
    void* window;  // a reference we hold (plat::create_window)
    uint64_t generation;
    VkSurfaceKHR host;
};
std::unordered_map<uint64_t, SurfaceInfo> g_surfaces;  // game handle -> current

// The game's surface and swapchain handles are ours (a host handle value could come back for another object once
// the host one behind it was re-made).
uint64_t g_next_handle = 0x0000FA4E00000001ull;

// The host surface behind a game handle, re-made on the current window if the OS replaced it. False: no window.
bool refresh_surface(SurfaceInfo& s) {
    uint64_t gen = plat::window_generation();
    if (s.host && s.generation == gen) return true;
    if (s.host) {
        p_vkDestroySurfaceKHR(s.instance, s.host, nullptr);
        plat::release_window(s.window);
        s.host = VK_NULL_HANDLE;
    }
    s.window = plat::create_window();
    s.generation = gen;
    uint64_t h = 0;
    VkResult r = VkResult(plat::vulkan_create_surface(s.instance, s.window, &h, reinterpret_cast<void*>(host_gipa)));
    log("vk: surface re-made on window %p (generation %llu): %d", s.window, (unsigned long long)gen, r);
    s.host = reinterpret_cast<VkSurfaceKHR>(h);
    return r == VK_SUCCESS;
}

VkSurfaceKHR host_surface(uint64_t game) {
    auto it = g_surfaces.find(game);
    if (it == g_surfaces.end()) return reinterpret_cast<VkSurfaceKHR>(game);
    refresh_surface(it->second);
    return it->second.host;
}

void w_vkCreateViSurfaceNN(CPU& c) {  // (instance, const VkViSurfaceCreateInfoNN*, alloc, VkSurfaceKHR*)
    auto* vi = reinterpret_cast<const VkViSurfaceCreateInfoNN*>(c.x[1]);
    uint64_t s = 0;
    auto r = VkResult(plat::vulkan_create_surface(arg<VkInstance>(c.x[0]), vi->window, &s,
                                                  reinterpret_cast<void*>(host_gipa)));
    log("vkCreateViSurfaceNN -> %s surface on %p: %d", plat::vulkan_surface_extension(), vi->window, r);
    if (r == VK_SUCCESS) {
        uint64_t game = g_next_handle++;
        st<uint64_t>(c.x[3], game);
        // The window came from nn::vi::GetNativeWindow (a reference the game never gives back): ours now.
        g_surfaces[game] = {arg<VkInstance>(c.x[0]), vi->window, plat::window_generation(), reinterpret_cast<VkSurfaceKHR>(s)};
    }
    c.x[0] = ret_u64(r);
}

void w_vkDestroySurfaceKHR(CPU& c) {  // (instance, surface, alloc)
    auto it = g_surfaces.find(c.x[1]);
    if (it == g_surfaces.end()) {
        p_vkDestroySurfaceKHR(arg<VkInstance>(c.x[0]), arg<VkSurfaceKHR>(c.x[1]), nullptr);
        return;
    }
    if (it->second.host) p_vkDestroySurfaceKHR(it->second.instance, it->second.host, nullptr);
    plat::release_window(it->second.window);
    g_surfaces.erase(it);
}

void w_vkGetPhysicalDeviceSurfaceSupportKHR(CPU& c) {  // (physical, family, surface, VkBool32*)
    c.x[0] = ret_u64(p_vkGetPhysicalDeviceSurfaceSupportKHR(arg<VkPhysicalDevice>(c.x[0]), uint32_t(c.x[1]),
                                                            host_surface(c.x[2]), arg<VkBool32*>(c.x[3])));
}

void w_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(CPU& c) {  // (physical, surface, caps*)
    c.x[0] = ret_u64(p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(arg<VkPhysicalDevice>(c.x[0]), host_surface(c.x[1]),
                                                                 arg<VkSurfaceCapabilitiesKHR*>(c.x[2])));
}

void w_vkGetPhysicalDeviceSurfaceFormatsKHR(CPU& c) {  // (physical, surface, count*, formats*)
    c.x[0] = ret_u64(p_vkGetPhysicalDeviceSurfaceFormatsKHR(arg<VkPhysicalDevice>(c.x[0]), host_surface(c.x[1]),
                                                            arg<uint32_t*>(c.x[2]), arg<VkSurfaceFormatKHR*>(c.x[3])));
}

void w_vkGetPhysicalDeviceSurfacePresentModesKHR(CPU& c) {  // (physical, surface, count*, modes*)
    c.x[0] = ret_u64(p_vkGetPhysicalDeviceSurfacePresentModesKHR(
        arg<VkPhysicalDevice>(c.x[0]), host_surface(c.x[1]), arg<uint32_t*>(c.x[2]), arg<VkPresentModeKHR*>(c.x[3])));
}

void w_vkCreateImage(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkImageCreateInfo guest{};
    if (!wasm::read_guest_memory(c.x[1], &guest, sizeof(guest))) fatal("VkImageCreateInfo is not committed guest memory");
    VkImageCreateInfo host{};
    host.sType = guest.sType;
    host.pNext = nullptr;
    host.flags = guest.flags;
    host.imageType = guest.imageType;
    host.format = guest.format;
    host.extent = guest.extent;
    host.mipLevels = guest.mipLevels;
    host.arrayLayers = guest.arrayLayers;
    host.samples = guest.samples;
    host.tiling = guest.tiling;
    host.usage = guest.usage;
    host.sharingMode = guest.sharingMode;
    host.queueFamilyIndexCount = guest.queueFamilyIndexCount;
    if (guest.queueFamilyIndexCount) {
        host.pQueueFamilyIndices = static_cast<const uint32_t*>(wasm::guest_memory_pointer(
            guest.pQueueFamilyIndices, size_t(guest.queueFamilyIndexCount) * sizeof(uint32_t)));
        if (!host.pQueueFamilyIndices) fatal("VkImageCreateInfo queue-family indices are not committed guest memory");
    }
    host.initialLayout = guest.initialLayout;
    VkImage image = VK_NULL_HANDLE;
    VkResult result = p_vkCreateImage(arg<VkDevice>(c.x[0]), &host, nullptr, &image);
    if (result == VK_SUCCESS && !wasm::write_guest_memory(c.x[3], &image, sizeof(image)))
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    c.x[0] = ret_u64(result);
#else
    c.x[0] = ret_u64(p_vkCreateImage(arg<VkDevice>(c.x[0]), arg<const VkImageCreateInfo*>(c.x[1]),
                                     nullptr, arg<VkImage*>(c.x[3])));
#endif
}

void w_vkCreateImageView(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkImageViewCreateInfo guest{};
    if (!wasm::read_guest_memory(c.x[1], &guest, sizeof(guest))) fatal("VkImageViewCreateInfo is not committed guest memory");
    VkImageViewCreateInfo host{};
    host.sType = guest.sType;
    host.pNext = nullptr;
    host.flags = guest.flags;
    host.image = guest.image;
    host.viewType = guest.viewType;
    host.format = guest.format;
    host.components = guest.components;
    host.subresourceRange = guest.subresourceRange;
    VkImageView view = VK_NULL_HANDLE;
    VkResult result = p_vkCreateImageView(arg<VkDevice>(c.x[0]), &host, nullptr, &view);
    if (result == VK_SUCCESS && !wasm::write_guest_memory(c.x[3], &view, sizeof(view)))
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    c.x[0] = ret_u64(result);
#else
    c.x[0] = ret_u64(p_vkCreateImageView(arg<VkDevice>(c.x[0]), arg<const VkImageViewCreateInfo*>(c.x[1]),
                                         nullptr, arg<VkImageView*>(c.x[3])));
#endif
}

void w_vkCreateSampler(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkSamplerCreateInfo guest{};
    if (!wasm::read_guest_memory(c.x[1], &guest, sizeof(guest))) fatal("VkSamplerCreateInfo is not committed guest memory");
    VkSamplerCreateInfo host{};
    host.sType = guest.sType;
    host.pNext = nullptr;
    host.flags = guest.flags;
    host.magFilter = guest.magFilter;
    host.minFilter = guest.minFilter;
    host.mipmapMode = guest.mipmapMode;
    host.addressModeU = guest.addressModeU;
    host.addressModeV = guest.addressModeV;
    host.addressModeW = guest.addressModeW;
    host.mipLodBias = guest.mipLodBias;
    host.anisotropyEnable = guest.anisotropyEnable;
    host.maxAnisotropy = guest.maxAnisotropy;
    host.compareEnable = guest.compareEnable;
    host.compareOp = guest.compareOp;
    host.minLod = guest.minLod;
    host.maxLod = guest.maxLod;
    host.borderColor = guest.borderColor;
    host.unnormalizedCoordinates = guest.unnormalizedCoordinates;
    VkSampler sampler = VK_NULL_HANDLE;
    VkResult result = p_vkCreateSampler(arg<VkDevice>(c.x[0]), &host, nullptr, &sampler);
    if (result == VK_SUCCESS && !wasm::write_guest_memory(c.x[3], &sampler, sizeof(sampler)))
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    c.x[0] = ret_u64(result);
#else
    c.x[0] = ret_u64(p_vkCreateSampler(arg<VkDevice>(c.x[0]), arg<const VkSamplerCreateInfo*>(c.x[1]),
                                       nullptr, arg<VkSampler*>(c.x[3])));
#endif
}

void w_vkCreateShaderModule(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkShaderModuleCreateInfo guest{};
    if (!wasm::read_guest_memory(c.x[1], &guest, sizeof(guest))) fatal("VkShaderModuleCreateInfo is not committed guest memory");
    if (guest.codeSize > std::numeric_limits<size_t>::max()) {
        c.x[0] = ret_u64(VK_ERROR_OUT_OF_HOST_MEMORY);
        return;
    }
    const auto* code = static_cast<const uint32_t*>(wasm::guest_memory_pointer(guest.pCode, static_cast<size_t>(guest.codeSize)));
    if (!code) {
        c.x[0] = ret_u64(VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    VkShaderModuleCreateInfo host{};
    host.sType = guest.sType;
    host.pNext = nullptr;
    host.flags = guest.flags;
    host.codeSize = static_cast<size_t>(guest.codeSize);
    host.pCode = code;
    VkShaderModule module = VK_NULL_HANDLE;
    VkResult result = p_vkCreateShaderModule(arg<VkDevice>(c.x[0]), &host, nullptr, &module);
    if (result == VK_SUCCESS && !wasm::write_guest_memory(c.x[3], &module, sizeof(module)))
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    c.x[0] = ret_u64(result);
#else
    c.x[0] = ret_u64(p_vkCreateShaderModule(arg<VkDevice>(c.x[0]), arg<const VkShaderModuleCreateInfo*>(c.x[1]),
                                            nullptr, arg<VkShaderModule*>(c.x[3])));
#endif
}

void w_vkBindImageMemory2(CPU& c) {
#if defined(__EMSCRIPTEN__)
    const uint32_t count = arg<uint32_t>(c.x[1]);
    std::vector<GuestVkBindImageMemoryInfo> guest(count);
    if (count && !wasm::read_guest_memory(c.x[2], guest.data(), guest.size() * sizeof(guest[0])))
        fatal("VkBindImageMemoryInfo array is not committed guest memory");
    std::vector<VkBindImageMemoryInfo> host(count);
    for (uint32_t i = 0; i < count; ++i) {
        host[i].sType = guest[i].sType;
        host[i].pNext = nullptr;
        host[i].image = guest[i].image;
        host[i].memory = guest[i].memory;
        host[i].memoryOffset = guest[i].memoryOffset;
    }
    c.x[0] = ret_u64(p_vkBindImageMemory2(arg<VkDevice>(c.x[0]), count, host.empty() ? nullptr : host.data()));
#else
    c.x[0] = ret_u64(p_vkBindImageMemory2(arg<VkDevice>(c.x[0]), arg<uint32_t>(c.x[1]),
                                           arg<const VkBindImageMemoryInfo*>(c.x[2])));
#endif
}

void w_vkBindImageMemory2KHR(CPU& c) {
#if defined(__EMSCRIPTEN__)
    w_vkBindImageMemory2(c);
#else
    c.x[0] = ret_u64(p_vkBindImageMemory2KHR(arg<VkDevice>(c.x[0]), arg<uint32_t>(c.x[1]),
                                              arg<const VkBindImageMemoryInfo*>(c.x[2])));
#endif
}

void w_vkGetImageMemoryRequirements2(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkImageMemoryRequirementsInfo2 guest_info{};
    GuestVkMemoryRequirements2 guest_out{};
    if (!wasm::read_guest_memory(c.x[1], &guest_info, sizeof(guest_info)) ||
        !wasm::read_guest_memory(c.x[2], &guest_out, sizeof(guest_out)))
        fatal("VkImageMemoryRequirementsInfo2 input/output is not committed guest memory");
    VkImageMemoryRequirementsInfo2 host_info{};
    host_info.sType = guest_info.sType;
    host_info.pNext = nullptr;
    host_info.image = guest_info.image;
    VkMemoryRequirements2 host_out{};
    host_out.sType = guest_out.sType;
    host_out.pNext = nullptr;
    p_vkGetImageMemoryRequirements2(arg<VkDevice>(c.x[0]), &host_info, &host_out);
    guest_out.memoryRequirements = host_out.memoryRequirements;
    if (!wasm::write_guest_memory(c.x[2], &guest_out, sizeof(guest_out)))
        fatal("VkMemoryRequirements2 image output could not be written");
#else
    p_vkGetImageMemoryRequirements2(arg<VkDevice>(c.x[0]), arg<const VkImageMemoryRequirementsInfo2*>(c.x[1]),
                                    arg<VkMemoryRequirements2*>(c.x[2]));
#endif
}

void w_vkGetImageMemoryRequirements2KHR(CPU& c) {
#if defined(__EMSCRIPTEN__)
    w_vkGetImageMemoryRequirements2(c);
#else
    p_vkGetImageMemoryRequirements2KHR(arg<VkDevice>(c.x[0]), arg<const VkImageMemoryRequirementsInfo2*>(c.x[1]),
                                        arg<VkMemoryRequirements2*>(c.x[2]));
#endif
}

void w_vkAllocateMemory(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkMemoryAllocateInfo guest{};
    if (!wasm::read_guest_memory(c.x[1], &guest, sizeof(guest))) fatal("VkMemoryAllocateInfo is not committed guest memory");
    VkMemoryAllocateInfo host{};
    host.sType = guest.sType;
    host.pNext = nullptr;
    host.allocationSize = guest.allocationSize;
    host.memoryTypeIndex = guest.memoryTypeIndex;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkResult result = p_vkAllocateMemory(arg<VkDevice>(c.x[0]), &host, nullptr, &memory);
    if (result == VK_SUCCESS && !wasm::write_guest_memory(c.x[3], &memory, sizeof(memory)))
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    c.x[0] = ret_u64(result);
#else
    c.x[0] = ret_u64(p_vkAllocateMemory(arg<VkDevice>(c.x[0]), arg<const VkMemoryAllocateInfo*>(c.x[1]),
                                         nullptr, arg<VkDeviceMemory*>(c.x[3])));
#endif
}

void w_vkCreateBuffer(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkBufferCreateInfo guest{};
    if (!wasm::read_guest_memory(c.x[1], &guest, sizeof(guest))) fatal("VkBufferCreateInfo is not committed guest memory");
    VkBufferCreateInfo host{};
    host.sType = guest.sType;
    host.pNext = nullptr;
    host.flags = guest.flags;
    host.size = guest.size;
    host.usage = guest.usage;
    host.sharingMode = guest.sharingMode;
    host.queueFamilyIndexCount = guest.queueFamilyIndexCount;
    if (guest.queueFamilyIndexCount) {
        host.pQueueFamilyIndices = static_cast<const uint32_t*>(wasm::guest_memory_pointer(
            guest.pQueueFamilyIndices, size_t(guest.queueFamilyIndexCount) * sizeof(uint32_t)));
        if (!host.pQueueFamilyIndices) fatal("VkBufferCreateInfo queue-family indices are not committed guest memory");
    }
    VkBuffer buffer = VK_NULL_HANDLE;
    VkResult result = p_vkCreateBuffer(arg<VkDevice>(c.x[0]), &host, nullptr, &buffer);
    if (result == VK_SUCCESS && !wasm::write_guest_memory(c.x[3], &buffer, sizeof(buffer)))
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    c.x[0] = ret_u64(result);
#else
    c.x[0] = ret_u64(p_vkCreateBuffer(arg<VkDevice>(c.x[0]), arg<const VkBufferCreateInfo*>(c.x[1]),
                                      nullptr, arg<VkBuffer*>(c.x[3])));
#endif
}

void w_vkBindBufferMemory2(CPU& c) {
#if defined(__EMSCRIPTEN__)
    const uint32_t count = arg<uint32_t>(c.x[1]);
    std::vector<GuestVkBindBufferMemoryInfo> guest(count);
    if (count && !wasm::read_guest_memory(c.x[2], guest.data(), guest.size() * sizeof(guest[0])))
        fatal("VkBindBufferMemoryInfo array is not committed guest memory");
    std::vector<VkBindBufferMemoryInfo> host(count);
    for (uint32_t i = 0; i < count; ++i) {
        host[i].sType = guest[i].sType;
        host[i].pNext = nullptr;
        host[i].buffer = guest[i].buffer;
        host[i].memory = guest[i].memory;
        host[i].memoryOffset = guest[i].memoryOffset;
    }
    c.x[0] = ret_u64(p_vkBindBufferMemory2(arg<VkDevice>(c.x[0]), count, host.empty() ? nullptr : host.data()));
#else
    c.x[0] = ret_u64(p_vkBindBufferMemory2(arg<VkDevice>(c.x[0]), arg<uint32_t>(c.x[1]),
                                            arg<const VkBindBufferMemoryInfo*>(c.x[2])));
#endif
}

void w_vkBindBufferMemory2KHR(CPU& c) {
#if defined(__EMSCRIPTEN__)
    w_vkBindBufferMemory2(c);
#else
    c.x[0] = ret_u64(p_vkBindBufferMemory2KHR(arg<VkDevice>(c.x[0]), arg<uint32_t>(c.x[1]),
                                               arg<const VkBindBufferMemoryInfo*>(c.x[2])));
#endif
}

void w_vkGetBufferMemoryRequirements2(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkBufferMemoryRequirementsInfo2 guest_info{};
    GuestVkMemoryRequirements2 guest_out{};
    if (!wasm::read_guest_memory(c.x[1], &guest_info, sizeof(guest_info)) ||
        !wasm::read_guest_memory(c.x[2], &guest_out, sizeof(guest_out)))
        fatal("VkBufferMemoryRequirementsInfo2 output/input is not committed guest memory");
    VkBufferMemoryRequirementsInfo2 host_info{};
    host_info.sType = guest_info.sType;
    host_info.pNext = nullptr;
    host_info.buffer = guest_info.buffer;
    VkMemoryRequirements2 host_out{};
    host_out.sType = guest_out.sType;
    host_out.pNext = nullptr;
    p_vkGetBufferMemoryRequirements2(arg<VkDevice>(c.x[0]), &host_info, &host_out);
    guest_out.memoryRequirements = host_out.memoryRequirements;
    if (!wasm::write_guest_memory(c.x[2], &guest_out, sizeof(guest_out)))
        fatal("VkMemoryRequirements2 output could not be written");
#else
    p_vkGetBufferMemoryRequirements2(arg<VkDevice>(c.x[0]), arg<const VkBufferMemoryRequirementsInfo2*>(c.x[1]),
                                     arg<VkMemoryRequirements2*>(c.x[2]));
#endif
}

void w_vkGetBufferMemoryRequirements2KHR(CPU& c) {
#if defined(__EMSCRIPTEN__)
    w_vkGetBufferMemoryRequirements2(c);
#else
    p_vkGetBufferMemoryRequirements2KHR(arg<VkDevice>(c.x[0]), arg<const VkBufferMemoryRequirementsInfo2*>(c.x[1]),
                                         arg<VkMemoryRequirements2*>(c.x[2]));
#endif
}

void w_vkMapMemory(CPU& c) {
#if defined(__EMSCRIPTEN__)
    uint64_t guest_address = 0;
    VkResult result = nx::vk_webgpu::map_guest_memory(arg<VkDeviceMemory>(c.x[1]), arg<VkDeviceSize>(c.x[2]),
                                                       arg<VkDeviceSize>(c.x[3]), &guest_address);
    if (result == VK_SUCCESS && !wasm_guest_write(c.x[5], &guest_address, sizeof(guest_address)))
        result = VK_ERROR_MEMORY_MAP_FAILED;
    c.x[0] = ret_u64(result);
#else
    c.x[0] = ret_u64(p_vkMapMemory(arg<VkDevice>(c.x[0]), arg<VkDeviceMemory>(c.x[1]), arg<VkDeviceSize>(c.x[2]),
                                  arg<VkDeviceSize>(c.x[3]), arg<VkMemoryMapFlags>(c.x[4]), arg<void**>(c.x[5])));
#endif
}

void w_vkUnmapMemory(CPU& c) {
#if defined(__EMSCRIPTEN__)
    nx::vk_webgpu::unmap_guest_memory(arg<VkDeviceMemory>(c.x[1]));
#else
    p_vkUnmapMemory(arg<VkDevice>(c.x[0]), arg<VkDeviceMemory>(c.x[1]));
#endif
}

void w_vkFlushMappedMemoryRanges(CPU& c) {
#if defined(__EMSCRIPTEN__)
    const uint32_t count = arg<uint32_t>(c.x[1]);
    std::vector<GuestVkMappedMemoryRange> guest(count);
    if (count && !wasm::read_guest_memory(c.x[2], guest.data(), guest.size() * sizeof(guest[0])))
        fatal("VkMappedMemoryRange array is not committed guest memory");
    std::vector<VkMappedMemoryRange> host(count);
    for (uint32_t i = 0; i < count; ++i) {
        host[i].sType = guest[i].sType;
        host[i].pNext = nullptr;
        host[i].memory = guest[i].memory;
        host[i].offset = guest[i].offset;
        host[i].size = guest[i].size;
    }
    c.x[0] = ret_u64(nx::vk_webgpu::flush_guest_memory_ranges(count, host.empty() ? nullptr : host.data()));
#else
    c.x[0] = ret_u64(p_vkFlushMappedMemoryRanges(arg<VkDevice>(c.x[0]), arg<uint32_t>(c.x[1]),
                                                 arg<const VkMappedMemoryRange*>(c.x[2])));
#endif
}

void w_vkInvalidateMappedMemoryRanges(CPU& c) {
#if defined(__EMSCRIPTEN__)
    const uint32_t count = arg<uint32_t>(c.x[1]);
    std::vector<GuestVkMappedMemoryRange> guest(count);
    if (count && !wasm::read_guest_memory(c.x[2], guest.data(), guest.size() * sizeof(guest[0])))
        fatal("VkMappedMemoryRange array is not committed guest memory");
    std::vector<VkMappedMemoryRange> host(count);
    for (uint32_t i = 0; i < count; ++i) {
        host[i].sType = guest[i].sType;
        host[i].pNext = nullptr;
        host[i].memory = guest[i].memory;
        host[i].offset = guest[i].offset;
        host[i].size = guest[i].size;
    }
    c.x[0] = ret_u64(nx::vk_webgpu::invalidate_guest_memory_ranges(count, host.empty() ? nullptr : host.data()));
#else
    c.x[0] = ret_u64(p_vkInvalidateMappedMemoryRanges(arg<VkDevice>(c.x[0]), arg<uint32_t>(c.x[1]),
                                                      arg<const VkMappedMemoryRange*>(c.x[2])));
#endif
}

void w_vkMapMemory2(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkMemoryMapInfo info{};
    uint64_t guest_address = 0;
    VkResult result = wasm::read_guest_memory(c.x[1], &info, sizeof(info))
        ? nx::vk_webgpu::map_guest_memory(info.memory, info.offset, info.size, &guest_address)
        : VK_ERROR_MEMORY_MAP_FAILED;
    if (result == VK_SUCCESS && !wasm_guest_write(c.x[2], &guest_address, sizeof(guest_address)))
        result = VK_ERROR_MEMORY_MAP_FAILED;
    c.x[0] = ret_u64(result);
#else
    c.x[0] = ret_u64(p_vkMapMemory2(arg<VkDevice>(c.x[0]), arg<const VkMemoryMapInfo*>(c.x[1]), arg<void**>(c.x[2])));
#endif
}

void w_vkMapMemory2KHR(CPU& c) {
#if defined(__EMSCRIPTEN__)
    w_vkMapMemory2(c);
#else
    c.x[0] = ret_u64(p_vkMapMemory2KHR(arg<VkDevice>(c.x[0]), arg<const VkMemoryMapInfo*>(c.x[1]), arg<void**>(c.x[2])));
#endif
}

void w_vkUnmapMemory2(CPU& c) {
#if defined(__EMSCRIPTEN__)
    GuestVkMemoryUnmapInfo info{};
    const bool valid = wasm::read_guest_memory(c.x[1], &info, sizeof(info));
    if (valid) nx::vk_webgpu::unmap_guest_memory(info.memory);
    c.x[0] = ret_u64(valid ? VK_SUCCESS : VK_ERROR_MEMORY_MAP_FAILED);
#else
    c.x[0] = ret_u64(p_vkUnmapMemory2(arg<VkDevice>(c.x[0]), arg<const VkMemoryUnmapInfo*>(c.x[1])));
#endif
}

void w_vkUnmapMemory2KHR(CPU& c) {
#if defined(__EMSCRIPTEN__)
    w_vkUnmapMemory2(c);
#else
    c.x[0] = ret_u64(p_vkUnmapMemory2KHR(arg<VkDevice>(c.x[0]), arg<const VkMemoryUnmapInfo*>(c.x[1])));
#endif
}


}  // namespace

namespace bridge {  // vk_bridge_shared.h

VkPhysicalDevice physical() { return g_physical; }
VkSurfaceKHR host_surface(uint64_t game) { return nx::vk::host_surface(game); }
VkSurfaceKHR refresh_host_surface(uint64_t game) {
    auto it = g_surfaces.find(game);
    return it != g_surfaces.end() && refresh_surface(it->second) ? it->second.host : VK_NULL_HANDLE;
}
uint64_t new_handle() { return g_next_handle++; }

}  // namespace bridge

namespace {

void w_create_debug_callback(CPU& c) {  // a handle that is never used: the host must not call guest callbacks
    st<uint64_t>(c.x[3], 0xDEB6);
    c.x[0] = VK_SUCCESS;
}
void w_destroy_debug_callback(CPU&) {}

}  // namespace

NX_HLE("vkGetInstanceProcAddr", w_vkGetInstanceProcAddr);
NX_HLE("vkGetDeviceProcAddr", w_vkGetDeviceProcAddr);
NX_HLE("vkEnumerateInstanceExtensionProperties", w_vkEnumerateInstanceExtensionProperties);
NX_HLE("vkEnumerateInstanceLayerProperties", w_vkEnumerateInstanceLayerProperties);
NX_HLE("vkCreateInstance", w_vkCreateInstance);
NX_HLE("vkDestroyInstance", w_vkDestroyInstance);
NX_HLE("vkEnumeratePhysicalDevices", w_vkEnumeratePhysicalDevices);
NX_HLE("vkCreateDevice", w_vkCreateDevice);
NX_HLE("vkGetPhysicalDeviceQueueFamilyProperties", w_vkGetPhysicalDeviceQueueFamilyProperties);
NX_HLE("vkGetPhysicalDeviceQueueFamilyProperties2", w_vkGetPhysicalDeviceQueueFamilyProperties2);
NX_HLE("vkGetPhysicalDeviceQueueFamilyProperties2KHR", w_vkGetPhysicalDeviceQueueFamilyProperties2KHR);
NX_HLE("vkGetDeviceQueue", w_vkGetDeviceQueue);
NX_HLE("vkGetPhysicalDeviceQueueFamilyProperties2KHR", w_vkGetPhysicalDeviceQueueFamilyProperties2);
NX_HLE("vkCreateViSurfaceNN", w_vkCreateViSurfaceNN);
NX_HLE("vkDestroySurfaceKHR", w_vkDestroySurfaceKHR);
NX_HLE("vkGetPhysicalDeviceSurfaceSupportKHR", w_vkGetPhysicalDeviceSurfaceSupportKHR);
NX_HLE("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", w_vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
NX_HLE("vkGetPhysicalDeviceSurfaceFormatsKHR", w_vkGetPhysicalDeviceSurfaceFormatsKHR);
NX_HLE("vkGetPhysicalDeviceSurfacePresentModesKHR", w_vkGetPhysicalDeviceSurfacePresentModesKHR);
NX_HLE("vkCreateImage", w_vkCreateImage);
NX_HLE("vkCreateImageView", w_vkCreateImageView);
NX_HLE("vkCreateSampler", w_vkCreateSampler);
NX_HLE("vkCreateShaderModule", w_vkCreateShaderModule);
NX_HLE("vkBindImageMemory2", w_vkBindImageMemory2);
NX_HLE("vkBindImageMemory2KHR", w_vkBindImageMemory2KHR);
NX_HLE("vkGetImageMemoryRequirements2", w_vkGetImageMemoryRequirements2);
NX_HLE("vkGetImageMemoryRequirements2KHR", w_vkGetImageMemoryRequirements2KHR);
NX_HLE("vkAllocateMemory", w_vkAllocateMemory);
NX_HLE("vkCreateBuffer", w_vkCreateBuffer);
NX_HLE("vkBindBufferMemory2", w_vkBindBufferMemory2);
NX_HLE("vkBindBufferMemory2KHR", w_vkBindBufferMemory2KHR);
NX_HLE("vkGetBufferMemoryRequirements2", w_vkGetBufferMemoryRequirements2);
NX_HLE("vkGetBufferMemoryRequirements2KHR", w_vkGetBufferMemoryRequirements2KHR);
NX_HLE("vkMapMemory", w_vkMapMemory);
NX_HLE("vkUnmapMemory", w_vkUnmapMemory);
NX_HLE("vkFlushMappedMemoryRanges", w_vkFlushMappedMemoryRanges);
NX_HLE("vkInvalidateMappedMemoryRanges", w_vkInvalidateMappedMemoryRanges);
NX_HLE("vkMapMemory2", w_vkMapMemory2);
NX_HLE("vkMapMemory2KHR", w_vkMapMemory2KHR);
NX_HLE("vkUnmapMemory2", w_vkUnmapMemory2);
NX_HLE("vkUnmapMemory2KHR", w_vkUnmapMemory2KHR);
NX_HLE("vkCreateDebugUtilsMessengerEXT", w_create_debug_callback);
NX_HLE("vkCreateDebugReportCallbackEXT", w_create_debug_callback);
NX_HLE("vkDestroyDebugUtilsMessengerEXT", w_destroy_debug_callback);
NX_HLE("vkDestroyDebugReportCallbackEXT", w_destroy_debug_callback);

}  // namespace nx::vk
