#include "vulkan_loader.h"

#include <dlfcn.h>  // dlopen, dlsym (Linux and FreeBSD)

#include <stdexcept>
#include <string>

// The function pointer variables, all null until loaded.
#define RGB_VK_DEFINE(name) PFN_##name name = nullptr;
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
RGB_VK_GLOBAL_FUNCTIONS(RGB_VK_DEFINE)
RGB_VK_INSTANCE_FUNCTIONS(RGB_VK_DEFINE)
RGB_VK_DEVICE_FUNCTIONS(RGB_VK_DEFINE)
#undef RGB_VK_DEFINE

namespace {
void missing(const char* name) {
    throw std::runtime_error(std::string("Vulkan function ") + name + " is not available");
}
}  // namespace

namespace vkloader {

void loadLibrary() {
    if (vkGetInstanceProcAddr) return;  // already loaded

    // The library stays loaded until the program exits (never dlclose'd), so
    // the function pointers can never dangle.
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        throw std::runtime_error("The Vulkan loader (libvulkan.so.1) is not installed");

    auto getProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
    if (!getProc) missing("vkGetInstanceProcAddr");

#define RGB_VK_LOAD(name)                                                          \
    name = reinterpret_cast<PFN_##name>(getProc(VK_NULL_HANDLE, #name));          \
    if (!name) missing(#name);
    RGB_VK_GLOBAL_FUNCTIONS(RGB_VK_LOAD)
#undef RGB_VK_LOAD

    vkGetInstanceProcAddr = getProc;  // set last: marks the library as fully loaded
}

// Instance and device functions are loaded all-or-nothing: first check that
// every name resolves, then assign. So after a failure the pointers are still
// null, and cleanup code can test e.g. `if (vkDestroyDevice)`.

void loadInstanceFunctions(VkInstance instance) {
#define RGB_VK_CHECK(name) if (!vkGetInstanceProcAddr(instance, #name)) missing(#name);
#define RGB_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name));
    RGB_VK_INSTANCE_FUNCTIONS(RGB_VK_CHECK)
    RGB_VK_INSTANCE_FUNCTIONS(RGB_VK_LOAD)
#undef RGB_VK_CHECK
#undef RGB_VK_LOAD
}

void loadDeviceFunctions(VkDevice device) {
#define RGB_VK_CHECK(name) if (!vkGetDeviceProcAddr(device, #name)) missing(#name);
#define RGB_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));
    RGB_VK_DEVICE_FUNCTIONS(RGB_VK_CHECK)
    RGB_VK_DEVICE_FUNCTIONS(RGB_VK_LOAD)
#undef RGB_VK_CHECK
#undef RGB_VK_LOAD
}

}  // namespace vkloader
