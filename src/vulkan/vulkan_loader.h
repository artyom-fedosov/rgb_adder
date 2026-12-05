#pragma once
// Loads Vulkan at run time instead of linking to libvulkan.
//
// Why: if the program linked libvulkan directly, it would not even start on a
// machine without the Vulkan loader installed, so it could never fall back to
// OpenGL. Instead we dlopen() the loader and fetch each function by name.
// (This is what the popular "volk" library does.)
//
// How Vulkan functions are fetched:
//   dlsym(lib, "vkGetInstanceProcAddr")       -> the one function the loader exports for us
//   vkGetInstanceProcAddr(NULL, name)         -> global functions (create the instance)
//   vkGetInstanceProcAddr(instance, name)     -> instance functions (query GPUs, create device)
//   vkGetDeviceProcAddr(device, name)         -> device functions: direct pointers into the
//                                                driver, skipping the loader's dispatch step
//
// CMake defines VK_NO_PROTOTYPES, so <vulkan/vulkan.h> only declares the
// function pointer *types* (PFN_vkXxx); the pointers themselves are below.

#include <vulkan/vulkan.h>

// Every Vulkan function the backend calls, grouped by how it is loaded.
#define RGB_VK_GLOBAL_FUNCTIONS(X)              \
    X(vkCreateInstance)                         \
    X(vkEnumerateInstanceLayerProperties)

#define RGB_VK_INSTANCE_FUNCTIONS(X)            \
    X(vkDestroyInstance)                        \
    X(vkEnumeratePhysicalDevices)               \
    X(vkGetPhysicalDeviceProperties)            \
    X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties)      \
    X(vkCreateDevice)                           \
    X(vkGetDeviceProcAddr)

#define RGB_VK_DEVICE_FUNCTIONS(X)              \
    X(vkDestroyDevice)                          \
    X(vkGetDeviceQueue)                         \
    X(vkDeviceWaitIdle)                         \
    X(vkCreateBuffer)                           \
    X(vkDestroyBuffer)                          \
    X(vkCreateImage)                            \
    X(vkDestroyImage)                           \
    X(vkCreateImageView)                        \
    X(vkDestroyImageView)                       \
    X(vkGetBufferMemoryRequirements)            \
    X(vkGetImageMemoryRequirements)             \
    X(vkAllocateMemory)                         \
    X(vkFreeMemory)                             \
    X(vkBindBufferMemory)                       \
    X(vkBindImageMemory)                        \
    X(vkMapMemory)                              \
    X(vkCreateShaderModule)                     \
    X(vkDestroyShaderModule)                    \
    X(vkCreateDescriptorSetLayout)              \
    X(vkDestroyDescriptorSetLayout)             \
    X(vkCreatePipelineLayout)                   \
    X(vkDestroyPipelineLayout)                  \
    X(vkCreateComputePipelines)                 \
    X(vkDestroyPipeline)                        \
    X(vkCreateDescriptorPool)                   \
    X(vkDestroyDescriptorPool)                  \
    X(vkAllocateDescriptorSets)                 \
    X(vkUpdateDescriptorSets)                   \
    X(vkCreateCommandPool)                      \
    X(vkDestroyCommandPool)                     \
    X(vkAllocateCommandBuffers)                 \
    X(vkResetCommandBuffer)                     \
    X(vkBeginCommandBuffer)                     \
    X(vkEndCommandBuffer)                       \
    X(vkCmdBindPipeline)                        \
    X(vkCmdBindDescriptorSets)                  \
    X(vkCmdPushConstants)                       \
    X(vkCmdDispatch)                            \
    X(vkCmdPipelineBarrier2)                    \
    X(vkCmdCopyBufferToImage)                   \
    X(vkCmdCopyImageToBuffer)                   \
    X(vkCmdResetQueryPool)                      \
    X(vkCmdWriteTimestamp2)                     \
    X(vkCreateQueryPool)                        \
    X(vkDestroyQueryPool)                       \
    X(vkGetQueryPoolResults)                    \
    X(vkCreateFence)                            \
    X(vkDestroyFence)                           \
    X(vkResetFences)                            \
    X(vkWaitForFences)                          \
    X(vkQueueSubmit2)

// Declare one global function pointer per function, with the real name, so
// the rest of the code calls vkCreateInstance(...) exactly as usual.
#define RGB_VK_DECLARE(name) extern PFN_##name name;
extern PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
RGB_VK_GLOBAL_FUNCTIONS(RGB_VK_DECLARE)
RGB_VK_INSTANCE_FUNCTIONS(RGB_VK_DECLARE)
RGB_VK_DEVICE_FUNCTIONS(RGB_VK_DECLARE)
#undef RGB_VK_DECLARE

namespace vkloader {
// Each step throws std::runtime_error if something is missing.
void loadLibrary();                         // dlopen + global functions
void loadInstanceFunctions(VkInstance instance);
void loadDeviceFunctions(VkDevice device);
}  // namespace vkloader
