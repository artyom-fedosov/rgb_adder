#include "vulkan_processor.h"


#include "add_rgb_spv.h"  // generated at build time: SPIR-V of shaders/add_rgb.comp

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {

// Name of a VkResult, for error messages. (Vulkan-Headers has a generated
// string_VkResult() in vk_enum_string_helper.h, but older distributions,
// e.g. Ubuntu 24.04, don't ship that header.)
std::string resultName(VkResult r) {
    switch (r) {
#define RGB_VK_CASE(name) case name: return #name;
        RGB_VK_CASE(VK_NOT_READY)
        RGB_VK_CASE(VK_TIMEOUT)
        RGB_VK_CASE(VK_INCOMPLETE)
        RGB_VK_CASE(VK_ERROR_OUT_OF_HOST_MEMORY)
        RGB_VK_CASE(VK_ERROR_OUT_OF_DEVICE_MEMORY)
        RGB_VK_CASE(VK_ERROR_INITIALIZATION_FAILED)
        RGB_VK_CASE(VK_ERROR_DEVICE_LOST)
        RGB_VK_CASE(VK_ERROR_MEMORY_MAP_FAILED)
        RGB_VK_CASE(VK_ERROR_LAYER_NOT_PRESENT)
        RGB_VK_CASE(VK_ERROR_EXTENSION_NOT_PRESENT)
        RGB_VK_CASE(VK_ERROR_FEATURE_NOT_PRESENT)
        RGB_VK_CASE(VK_ERROR_INCOMPATIBLE_DRIVER)
        RGB_VK_CASE(VK_ERROR_TOO_MANY_OBJECTS)
        RGB_VK_CASE(VK_ERROR_FORMAT_NOT_SUPPORTED)
        RGB_VK_CASE(VK_ERROR_OUT_OF_POOL_MEMORY)
#undef RGB_VK_CASE
        default: return "VkResult " + std::to_string(int(r));
    }
}

}  // namespace

// Every Vulkan call returns a VkResult; turn failures into exceptions so the
// GUI can show them in a message box.
#define VK_CHECK(call)                                                             \
    do {                                                                           \
        VkResult r_ = (call);                                                      \
        if (r_ != VK_SUCCESS)                                                      \
            throw std::runtime_error(std::string(#call) + " failed: " +            \
                                     resultName(r_));                              \
    } while (0)

namespace {

constexpr uint32_t kWorkgroupSize = 16;  // must match local_size_x/y in the shader
constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UINT;  // "rgba8ui" in the shader

#ifdef NDEBUG
constexpr bool kEnableValidation = false;
#else
constexpr bool kEnableValidation = true;
#endif

VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT,
                                             VkDebugUtilsMessageTypeFlagsEXT,
                                             const VkDebugUtilsMessengerCallbackDataEXT* data,
                                             void*) {
    std::fprintf(stderr, "[validation] %s\n\n", data->pMessage);
    return VK_FALSE;
}

// A pipeline barrier on one image. It does two things:
//  * synchronization: work in srcStage/srcAccess must finish (and its writes
//    become visible) before work in dstStage/dstAccess starts;
//  * a layout transition: GPUs store images in different internal layouts
//    depending on use (copy destination, shader storage, copy source...).
void imageBarrier(VkCommandBuffer cmd, VkImage image,
                  VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                  VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess,
                  VkImageLayout oldLayout, VkImageLayout newLayout) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask = dstStage;
    b.dstAccessMask = dstAccess;
    b.oldLayout = oldLayout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

}  // namespace

// ===========================================================================
// Setup (done once)
// ===========================================================================

std::unique_ptr<ImageProcessor> createVulkanProcessor() {
    return std::make_unique<VulkanImageProcessor>();
}

VulkanImageProcessor::VulkanImageProcessor() {
    // If any step fails, free what was already created before passing the
    // error on: the app may continue with another API (OpenGL), so leaking a
    // half-built Vulkan device would waste GPU memory for the whole session.
    try {
        vkloader::loadLibrary();  // dlopen libvulkan; throws if not installed
        createInstance();
        pickPhysicalDevice();
        createDevice();
        createPipeline();
        createCommandObjects();
    } catch (...) {
        destroyAll();
        throw;
    }
}

void VulkanImageProcessor::createInstance() {
    // The instance is the connection to the Vulkan loader. Layers such as the
    // validation layer (checks every call for mistakes) are enabled here.
    std::vector<const char*> layers, extensions;
    if (kEnableValidation) {
        uint32_t n = 0;
        vkEnumerateInstanceLayerProperties(&n, nullptr);
        std::vector<VkLayerProperties> avail(n);
        vkEnumerateInstanceLayerProperties(&n, avail.data());
        for (auto& l : avail)
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
                layers.push_back("VK_LAYER_KHRONOS_validation");
                extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            }
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "rgb_adder";
    app.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledLayerCount = (uint32_t)layers.size();
    ci.ppEnabledLayerNames = layers.data();
    ci.enabledExtensionCount = (uint32_t)extensions.size();
    ci.ppEnabledExtensionNames = extensions.data();
    VK_CHECK(vkCreateInstance(&ci, nullptr, &instance_));
    vkloader::loadInstanceFunctions(instance_);

    if (!layers.empty()) {
        VkDebugUtilsMessengerCreateInfoEXT mci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        mci.pfnUserCallback = debugCallback;
        // Extension functions must be looked up by name.
        auto create = (PFN_vkCreateDebugUtilsMessengerEXT)
            vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT");
        VK_CHECK(create(instance_, &mci, nullptr, &messenger_));
    }
}

void VulkanImageProcessor::pickPhysicalDevice() {
    // Pick a GPU that supports Vulkan 1.3 and has a compute queue, preferring
    // real GPUs over CPU implementations such as llvmpipe.
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> devices(n);
    vkEnumeratePhysicalDevices(instance_, &n, devices.data());

    int bestScore = -1;
    for (VkPhysicalDevice pd : devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd, &p);
        if (p.apiVersion < VK_API_VERSION_1_3) continue;

        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> families(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, families.data());
        for (uint32_t i = 0; i < qn; ++i) {
            if (!(families[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) continue;
            int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU   ? 3
                      : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                      : 1;
            if (score > bestScore) {
                bestScore = score;
                physicalDevice_ = pd;
                queueFamily_ = i;
                props_ = p;
            }
            break;
        }
    }
    if (!physicalDevice_)
        throw std::runtime_error("No Vulkan 1.3 device with a compute queue was found");
    deviceName_ = props_.deviceName;
}

void VulkanImageProcessor::createDevice() {
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queueFamily_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;

    // Optional features must be switched on explicitly. synchronization2 gives
    // the clearer vkCmdPipelineBarrier2 API used below.
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.synchronization2 = VK_TRUE;

    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &f13;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    VK_CHECK(vkCreateDevice(physicalDevice_, &dci, nullptr, &device_));
    vkloader::loadDeviceFunctions(device_);
    vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);
}

void VulkanImageProcessor::createPipeline() {
    // Descriptor set layout: binding 0 and 1 are storage images (see shader).
    VkDescriptorSetLayoutBinding bindings[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 2;
    lci.pBindings = bindings;
    VK_CHECK(vkCreateDescriptorSetLayout(device_, &lci, nullptr, &setLayout_));

    // Pipeline layout: the set layout + a 16-byte push constant (ivec4 offset).
    VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(int32_t)};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &setLayout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pc;
    VK_CHECK(vkCreatePipelineLayout(device_, &plci, nullptr, &pipelineLayout_));

    // Shader module -> compute pipeline. The SPIR-V was compiled from GLSL by
    // glslc at build time and embedded in the executable (add_rgb_spv.h).
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = add_rgb_spv_size;
    smci.pCode = reinterpret_cast<const uint32_t*>(add_rgb_spv);  // array is alignas(4)
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(device_, &smci, nullptr, &module));

    VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = module;
    cpci.stage.pName = "main";
    cpci.layout = pipelineLayout_;
    VkResult r = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipeline_);
    vkDestroyShaderModule(device_, module, nullptr);  // not needed after pipeline creation
    VK_CHECK(r);

    // One descriptor set with two storage-image slots. We fill it in later,
    // when we know which images to point it at (setImage).
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2};
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.maxSets = 1;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &size;
    VK_CHECK(vkCreateDescriptorPool(device_, &dpci, nullptr, &descriptorPool_));

    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dsai.descriptorPool = descriptorPool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &setLayout_;
    VK_CHECK(vkAllocateDescriptorSets(device_, &dsai, &descriptorSet_));
}

void VulkanImageProcessor::createCommandObjects() {
    // RESET_COMMAND_BUFFER lets us re-record the same command buffer each time.
    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = queueFamily_;
    VK_CHECK(vkCreateCommandPool(device_, &cpci, nullptr, &commandPool_));

    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = commandPool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VK_CHECK(vkAllocateCommandBuffers(device_, &cbai, &cmd_));

    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK_CHECK(vkCreateFence(device_, &fci, nullptr, &fence_));

    // Timestamp queries measure GPU time. Only if the queue supports them.
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice_, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> families(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice_, &qn, families.data());
    if (families[queueFamily_].timestampValidBits > 0) {
        VkQueryPoolCreateInfo qpci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = 2;
        VK_CHECK(vkCreateQueryPool(device_, &qpci, nullptr, &timestampPool_));
    }
}

// ===========================================================================
// Per-image resources
// ===========================================================================

uint32_t VulkanImageProcessor::findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags want) const {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((typeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
            return i;
    return UINT32_MAX;
}

VulkanImageProcessor::GpuImage VulkanImageProcessor::createStorageImage(uint32_t w, uint32_t h) {
    GpuImage g;
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = kFormat;
    ici.extent = {w, h, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;  // GPU-friendly layout, not CPU-readable
    ici.usage = VK_IMAGE_USAGE_STORAGE_BIT |       // imageLoad/imageStore in shaders
                VK_IMAGE_USAGE_TRANSFER_DST_BIT |  // copy into it
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT;   // copy out of it
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VK_CHECK(vkCreateImage(device_, &ici, nullptr, &g.image));

    // Images go in DEVICE_LOCAL memory: the GPU's own fast memory.
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device_, g.image, &req);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX) mai.memoryTypeIndex = findMemoryType(req.memoryTypeBits, 0);
    VK_CHECK(vkAllocateMemory(device_, &mai, nullptr, &g.memory));
    VK_CHECK(vkBindImageMemory(device_, g.image, g.memory, 0));

    // Shaders access images through an image view.
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = g.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = kFormat;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VK_CHECK(vkCreateImageView(device_, &vci, nullptr, &g.view));
    return g;
}

void VulkanImageProcessor::destroyImageResources() {
    if (device_ == VK_NULL_HANDLE) return;
    for (GpuImage* g : {&src_, &dst_}) {
        if (g->view) vkDestroyImageView(device_, g->view, nullptr);
        if (g->image) vkDestroyImage(device_, g->image, nullptr);
        if (g->memory) vkFreeMemory(device_, g->memory, nullptr);
        *g = {};
    }
    if (staging_) vkDestroyBuffer(device_, staging_, nullptr);
    if (stagingMemory_) vkFreeMemory(device_, stagingMemory_, nullptr);  // also unmaps
    staging_ = VK_NULL_HANDLE;
    stagingMemory_ = VK_NULL_HANDLE;
    stagingMapped_ = nullptr;
    width_ = height_ = 0;
}

void VulkanImageProcessor::setImage(const uint8_t* rgba, uint32_t width, uint32_t height) {
    const uint32_t maxDim = props_.limits.maxImageDimension2D;
    if (width == 0 || height == 0 || width > maxDim || height > maxDim)
        throw std::runtime_error("Image size " + std::to_string(width) + "x" +
                                 std::to_string(height) + " is not supported (max " +
                                 std::to_string(maxDim) + " per side on this device)");

    // Make sure the GPU isn't still using the old resources, then replace them.
    VK_CHECK(vkDeviceWaitIdle(device_));
    destroyImageResources();
    width_ = width;
    height_ = height;
    src_ = createStorageImage(width, height);  // original pixels
    dst_ = createStorageImage(width, height);  // shader output

    // Staging buffer: CPU-visible memory used to move pixels to/from the GPU
    // images (the CPU can't write optimal-tiling images directly).
    const VkDeviceSize size = VkDeviceSize(width) * height * 4;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VK_CHECK(vkCreateBuffer(device_, &bci, nullptr, &staging_));

    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device_, staging_, &req);
    const VkMemoryPropertyFlags visible =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // HOST_CACHED makes CPU reads of the result fast; fall back if unavailable.
    uint32_t type = findMemoryType(req.memoryTypeBits, visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (type == UINT32_MAX) type = findMemoryType(req.memoryTypeBits, visible);
    if (type == UINT32_MAX) throw std::runtime_error("No host-visible memory type");
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    VK_CHECK(vkAllocateMemory(device_, &mai, nullptr, &stagingMemory_));
    VK_CHECK(vkBindBufferMemory(device_, staging_, stagingMemory_, 0));
    VK_CHECK(vkMapMemory(device_, stagingMemory_, 0, VK_WHOLE_SIZE, 0, &stagingMapped_));
    std::memcpy(stagingMapped_, rgba, size);

    // Point the descriptor set at the two new images. Storage images are
    // accessed in the GENERAL layout.
    VkDescriptorImageInfo infos[2] = {
        {VK_NULL_HANDLE, src_.view, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, dst_.view, VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = descriptorSet_;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[i].pImageInfo = &infos[i];
    }
    vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);

    // Record + run the upload: staging buffer -> src image.
    VK_CHECK(vkResetCommandBuffer(cmd_, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd_, &bi));

    // UNDEFINED -> TRANSFER_DST: "I'm about to copy into this image".
    imageBarrier(cmd_, src_.image,
                 VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width, height, 1};
    vkCmdCopyBufferToImage(cmd_, staging_, src_.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    // TRANSFER_DST -> GENERAL: the copy must finish before shaders read it.
    // The src image then stays in GENERAL for all later apply() calls.
    imageBarrier(cmd_, src_.image,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);

    VK_CHECK(vkEndCommandBuffer(cmd_));
    submitAndWait();
}

// ===========================================================================
// Processing (every time the R/G/B values change)
// ===========================================================================

double VulkanImageProcessor::apply(int addR, int addG, int addB, uint8_t* outRgba) {
    if (!src_.image) throw std::runtime_error("No image loaded");

    VK_CHECK(vkResetCommandBuffer(cmd_, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd_, &bi));

    if (timestampPool_) vkCmdResetQueryPool(cmd_, timestampPool_, 0, 2);

    // dst: UNDEFINED -> GENERAL. UNDEFINED means "old contents don't matter"
    // (we overwrite every pixel). The source stage is COPY so this waits for
    // the previous apply()'s copy-out of this image to be done.
    imageBarrier(cmd_, dst_.image,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_NONE,
                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                 VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);

    // Run the shader: one thread per pixel, 16x16 threads per workgroup.
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_,
                            0, 1, &descriptorSet_, 0, nullptr);
    const int32_t offset[4] = {addR, addG, addB, 0};
    vkCmdPushConstants(cmd_, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT,
                       0, sizeof(offset), offset);

    if (timestampPool_)
        vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, timestampPool_, 0);
    vkCmdDispatch(cmd_, (width_ + kWorkgroupSize - 1) / kWorkgroupSize,
                        (height_ + kWorkgroupSize - 1) / kWorkgroupSize, 1);
    if (timestampPool_)
        vkCmdWriteTimestamp2(cmd_, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, timestampPool_, 1);

    // dst: GENERAL -> TRANSFER_SRC. Shader writes must finish before the copy reads.
    imageBarrier(cmd_, dst_.image,
                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                 VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width_, height_, 1};
    vkCmdCopyImageToBuffer(cmd_, dst_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           staging_, 1, &region);

    // Make the copied data visible to the CPU.
    VkBufferMemoryBarrier2 bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    bb.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    bb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    bb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    bb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.buffer = staging_;
    bb.size = VK_WHOLE_SIZE;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &bb;
    vkCmdPipelineBarrier2(cmd_, &dep);

    VK_CHECK(vkEndCommandBuffer(cmd_));
    submitAndWait();

    std::memcpy(outRgba, stagingMapped_, size_t(width_) * height_ * 4);

    if (!timestampPool_) return -1.0;
    uint64_t ts[2];
    VK_CHECK(vkGetQueryPoolResults(device_, timestampPool_, 0, 2, sizeof(ts), ts, sizeof(uint64_t),
                                   VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
    return double(ts[1] - ts[0]) * props_.limits.timestampPeriod / 1e6;  // ns -> ms
}

void VulkanImageProcessor::submitAndWait() {
    VkCommandBufferSubmitInfo cbsi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbsi.commandBuffer = cmd_;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbsi;
    VK_CHECK(vkQueueSubmit2(queue_, 1, &si, fence_));
    VK_CHECK(vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX));
    VK_CHECK(vkResetFences(device_, 1, &fence_));
}

// ===========================================================================
// Cleanup: destroy in reverse order of creation
// ===========================================================================

VulkanImageProcessor::~VulkanImageProcessor() { destroyAll(); }

// Safe to call on a partly constructed object: every handle starts as
// VK_NULL_HANDLE, and destroying VK_NULL_HANDLE is allowed by the spec.
void VulkanImageProcessor::destroyAll() {
    // The function pointers are null if loading them failed (see vulkan_loader.cpp).
    if (device_ && vkDestroyDevice) {
        vkDeviceWaitIdle(device_);
        destroyImageResources();
        if (timestampPool_) vkDestroyQueryPool(device_, timestampPool_, nullptr);
        vkDestroyFence(device_, fence_, nullptr);
        vkDestroyCommandPool(device_, commandPool_, nullptr);        // frees cmd_
        vkDestroyDescriptorPool(device_, descriptorPool_, nullptr);  // frees the set
        vkDestroyPipeline(device_, pipeline_, nullptr);
        vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (messenger_ && vkGetInstanceProcAddr) {
        auto destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)
            vkGetInstanceProcAddr(instance_, "vkDestroyDebugUtilsMessengerEXT");
        destroy(instance_, messenger_, nullptr);
    }
    if (instance_ && vkDestroyInstance) vkDestroyInstance(instance_, nullptr);
    device_ = VK_NULL_HANDLE;
    messenger_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
}
