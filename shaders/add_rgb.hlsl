// HLSL version of add_rgb.comp (used on Windows with Direct3D 12, shader model 5.1).
// Adds (R, G, B) offsets to every pixel, clamping each channel to 0..255.
//
// GLSL (Vulkan)                          HLSL (Direct3D)
// layout(local_size_x=16, ...)           [numthreads(16, 16, 1)]
// layout(binding=0) readonly uimage2D    Texture2D<uint4>   : register(t0)
// layout(binding=1) writeonly uimage2D   RWTexture2D<uint4> : register(u0)
// push_constant block                    cbuffer            : register(b0),
//                                        filled from root constants
// gl_GlobalInvocationID                  SV_DispatchThreadID

cbuffer Params : register(b0) {
    int4 offset;  // .rgb = values to add (may be negative), .a unused
};

Texture2D<uint4>   srcImage : register(t0);
RWTexture2D<uint4> dstImage : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    // The image size is rarely a multiple of 16: skip threads outside it.
    uint width, height;
    srcImage.GetDimensions(width, height);
    if (id.x >= width || id.y >= height) {
        return;
    }

    uint4 pixel = srcImage.Load(int3(id.xy, 0));
    int3 rgb = clamp(int3(pixel.rgb) + offset.rgb, 0, 255);
    dstImage[id.xy] = uint4(uint3(rgb), pixel.a);   // alpha unchanged
}
