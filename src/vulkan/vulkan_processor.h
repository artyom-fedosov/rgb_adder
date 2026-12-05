#pragma once
// Vulkan backend (Linux, FreeBSD). It knows nothing about Qt: it takes and
// returns plain RGBA8 pixel arrays (see ../image_processor.h).

#include "vulkan_loader.h"  // Vulkan types + run-time loaded functions

#include <cstdint>
#include <string>

#include "../image_processor.h"

class VulkanImageProcessor final : public ImageProcessor {
public:
    // Creates instance, device, pipeline... Throws std::runtime_error on failure.
    VulkanImageProcessor();
    ~VulkanImageProcessor();
    VulkanImageProcessor(const VulkanImageProcessor&) = delete;
    VulkanImageProcessor& operator=(const VulkanImageProcessor&) = delete;

    std::string apiName() const override { return "Vulkan 1.3"; }
    std::string deviceName() const override { return deviceName_; }
    bool runsOnCpu() const override { return props_.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU; }

    // Uploads an image to the GPU (once per opened file).
    // `rgba` is width*height pixels, 4 bytes each (R, G, B, A), no row padding.
    void setImage(const uint8_t* rgba, uint32_t width, uint32_t height) override;

    // Runs the compute shader with the given offsets and copies the result into
    // `outRgba` (same layout as setImage). Returns GPU time in milliseconds,
    // or a negative value if timestamps aren't supported.
    double apply(int addR, int addG, int addB, uint8_t* outRgba) override;

private:
    void createInstance();
    void pickPhysicalDevice();
    void createDevice();
    void createPipeline();
    void createCommandObjects();
    void destroyImageResources();
    void destroyAll();
    void submitAndWait();

    struct GpuImage {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    GpuImage createStorageImage(uint32_t width, uint32_t height);
    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags want) const;

    // Device-level objects (created once)
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props_{};
    std::string deviceName_;
    uint32_t queueFamily_ = 0;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet_ = VK_NULL_HANDLE;

    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkQueryPool timestampPool_ = VK_NULL_HANDLE;  // null if unsupported

    // Per-image objects (recreated when a new image is opened)
    uint32_t width_ = 0, height_ = 0;
    GpuImage src_, dst_;
    VkBuffer staging_ = VK_NULL_HANDLE;           // CPU <-> GPU transfer buffer
    VkDeviceMemory stagingMemory_ = VK_NULL_HANDLE;
    void* stagingMapped_ = nullptr;
};
