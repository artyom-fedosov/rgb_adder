// Metal Shading Language version of add_rgb.comp (used on macOS).
// Adds (R, G, B) offsets to every pixel, clamping each channel to 0..255.
//
// GLSL (Vulkan)                          Metal
// layout(local_size_x=16, ...)           set by the host (threadsPerThreadgroup)
// layout(binding=0) uimage2D             [[texture(0)]] texture2d<uint, access::read>
// push_constant block                    [[buffer(0)]] constant Params&
// gl_GlobalInvocationID.xy               [[thread_position_in_grid]]

#include <metal_stdlib>
using namespace metal;

struct Params {
    int4 offset;  // .rgb = values to add (may be negative), .a unused
};

kernel void add_rgb(texture2d<uint, access::read>  srcImage [[texture(0)]],
                    texture2d<uint, access::write> dstImage [[texture(1)]],
                    constant Params&               params   [[buffer(0)]],
                    uint2                          pos      [[thread_position_in_grid]]) {
    // The image size is rarely a multiple of 16: skip threads outside it.
    if (pos.x >= srcImage.get_width() || pos.y >= srcImage.get_height()) {
        return;
    }

    uint4 pixel = srcImage.read(pos);
    int3 rgb = clamp(int3(pixel.rgb) + params.offset.rgb, 0, 255);
    dstImage.write(uint4(uint3(rgb), pixel.a), pos);   // alpha unchanged
}
