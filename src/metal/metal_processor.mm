// Metal backend (macOS). Objective-C++: C++ mixed with Objective-C, the
// language of Apple's frameworks. Compiled with ARC (automatic reference
// counting), so Metal objects are freed automatically: no destroy calls.
//
// Same steps as the Vulkan backend, with Metal doing much more for you:
//
//   Vulkan                                   Metal
//   instance + physical + logical device     MTLCreateSystemDefaultDevice()
//   VkQueue                                  MTLCommandQueue
//   descriptor set layout + pipeline layout  (none: bindings are indices in the shader)
//   VkPipeline                               MTLComputePipelineState
//   descriptor sets                          [encoder setTexture:atIndex:]
//   push constants                           [encoder setBytes:length:atIndex:]
//   VkDeviceMemory + memory types            storage mode on each resource
//   pipeline barriers + image layouts        automatic (Metal tracks hazards)
//   fence                                    [commandBuffer waitUntilCompleted]

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <cstring>
#include <stdexcept>
#include <string>

#include "../image_processor.h"
#include "add_rgb_metal.h"  // generated: Metal shader source (shaders/add_rgb.metal)

namespace {

constexpr NSUInteger kThreadgroupSize = 16;  // 16x16 threads, as in the Vulkan version

std::string describe(NSError* error) {
    return error ? std::string(error.localizedDescription.UTF8String) : std::string("unknown error");
}

class MetalImageProcessor final : public ImageProcessor {
public:
    MetalImageProcessor() {
        // The device is the GPU. One call replaces instance + physical device
        // + logical device in Vulkan.
        device_ = MTLCreateSystemDefaultDevice();
        if (!device_) throw std::runtime_error("No Metal device found");
        deviceName_ = device_.name.UTF8String;

        queue_ = [device_ newCommandQueue];

        // Compile the shader from source at run time. (Apps often precompile
        // with the `metal` tool from Xcode; run-time compilation only needs the
        // Command Line Tools.)
        NSString* source = [NSString stringWithUTF8String:reinterpret_cast<const char*>(add_rgb_metal)];
        NSError* error = nil;
        id<MTLLibrary> library = [device_ newLibraryWithSource:source options:nil error:&error];
        if (!library) throw std::runtime_error("Metal shader compile failed: " + describe(error));

        id<MTLFunction> function = [library newFunctionWithName:@"add_rgb"];
        if (!function) throw std::runtime_error("Kernel add_rgb not found in the shader");

        pipeline_ = [device_ newComputePipelineStateWithFunction:function error:&error];
        if (!pipeline_) throw std::runtime_error("Metal pipeline creation failed: " + describe(error));
    }

    std::string apiName() const override { return "Metal"; }
    std::string deviceName() const override { return deviceName_; }
    bool runsOnCpu() const override { return false; }  // Metal is always a real GPU

    void setImage(const uint8_t* rgba, uint32_t width, uint32_t height) override {
        constexpr uint32_t kMaxDim = 16384;  // supported by all Macs with Metal 2+
        if (width == 0 || height == 0 || width > kMaxDim || height > kMaxDim)
            throw std::runtime_error("Image size " + std::to_string(width) + "x" +
                                     std::to_string(height) + " is not supported (max " +
                                     std::to_string(kMaxDim) + " per side)");
        width_ = width;
        height_ = height;
        const NSUInteger bytesPerRow = NSUInteger(width) * 4;
        const NSUInteger size = bytesPerRow * height;

        // Textures in Private storage live in GPU memory only (like DEVICE_LOCAL
        // in Vulkan). RGBA8Uint = the shader sees integers 0..255.
        MTLTextureDescriptor* desc =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Uint
                                                               width:width
                                                              height:height
                                                           mipmapped:NO];
        desc.storageMode = MTLStorageModePrivate;
        desc.usage = MTLTextureUsageShaderRead;
        src_ = [device_ newTextureWithDescriptor:desc];
        desc.usage = MTLTextureUsageShaderWrite;
        dst_ = [device_ newTextureWithDescriptor:desc];

        // Shared storage = visible to CPU and GPU: the staging buffer.
        staging_ = [device_ newBufferWithLength:size options:MTLResourceStorageModeShared];
        if (!src_ || !dst_ || !staging_) throw std::runtime_error("Out of GPU memory");
        std::memcpy(staging_.contents, rgba, size);

        // Upload: staging buffer -> src texture, with a blit (copy) encoder.
        // No barriers or layouts: Metal works out the ordering itself.
        id<MTLCommandBuffer> cb = [queue_ commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        [blit copyFromBuffer:staging_
                sourceOffset:0
           sourceBytesPerRow:bytesPerRow
         sourceBytesPerImage:size
                  sourceSize:MTLSizeMake(width, height, 1)
                   toTexture:src_
            destinationSlice:0
            destinationLevel:0
           destinationOrigin:MTLOriginMake(0, 0, 0)];
        [blit endEncoding];
        submitAndWait(cb);
    }

    double apply(int addR, int addG, int addB, uint8_t* outRgba) override {
        if (!src_) throw std::runtime_error("No image loaded");
        const NSUInteger bytesPerRow = NSUInteger(width_) * 4;
        const NSUInteger size = bytesPerRow * height_;

        id<MTLCommandBuffer> cb = [queue_ commandBuffer];

        // 1. Compute pass: bind pipeline + textures + parameters, dispatch.
        id<MTLComputeCommandEncoder> compute = [cb computeCommandEncoder];
        [compute setComputePipelineState:pipeline_];
        [compute setTexture:src_ atIndex:0];  // [[texture(0)]] in the shader
        [compute setTexture:dst_ atIndex:1];  // [[texture(1)]]
        const int32_t offset[4] = {addR, addG, addB, 0};
        [compute setBytes:offset length:sizeof(offset) atIndex:0];  // [[buffer(0)]]
        const MTLSize groupSize = MTLSizeMake(kThreadgroupSize, kThreadgroupSize, 1);
        const MTLSize groupCount = MTLSizeMake((width_ + kThreadgroupSize - 1) / kThreadgroupSize,
                                               (height_ + kThreadgroupSize - 1) / kThreadgroupSize, 1);
        [compute dispatchThreadgroups:groupCount threadsPerThreadgroup:groupSize];
        [compute endEncoding];

        // 2. Copy the result into the CPU-visible staging buffer. Metal sees
        //    that this reads dst_, which the compute pass wrote, and waits.
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        [blit copyFromTexture:dst_
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(width_, height_, 1)
                        toBuffer:staging_
               destinationOffset:0
          destinationBytesPerRow:bytesPerRow
        destinationBytesPerImage:size];
        [blit endEncoding];

        submitAndWait(cb);
        std::memcpy(outRgba, staging_.contents, size);

        // GPU start/end of the whole command buffer (compute + copy), in seconds.
        return (cb.GPUEndTime - cb.GPUStartTime) * 1000.0;
    }

private:
    static void submitAndWait(id<MTLCommandBuffer> cb) {
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status == MTLCommandBufferStatusError)
            throw std::runtime_error("Metal command buffer failed: " + describe(cb.error));
    }

    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLComputePipelineState> pipeline_ = nil;
    std::string deviceName_;

    uint32_t width_ = 0, height_ = 0;
    id<MTLTexture> src_ = nil;
    id<MTLTexture> dst_ = nil;
    id<MTLBuffer> staging_ = nil;
};

}  // namespace

std::unique_ptr<ImageProcessor> createMetalProcessor() {
    return std::make_unique<MetalImageProcessor>();
}
