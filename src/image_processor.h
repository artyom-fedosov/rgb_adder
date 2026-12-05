#pragma once
// The GPU interface the GUI talks to. CMake compiles the backends that fit the
// platform, and createImageProcessor() picks one at run time:
//
//   Linux, FreeBSD -> src/vulkan/  (Vulkan 1.3), falling back to
//                     src/opengl/  (OpenGL 4.3)
//   macOS          -> src/metal/   (Metal)
//   Windows        -> src/d3d11/   (Direct3D 11)
//
// Each backend implements the same two steps:
//   setImage(): upload the original pixels to a GPU texture (once per file)
//   apply():    run the compute shader with (R, G, B) offsets, read result back
//
// Pixels are always tightly packed RGBA, 8 bits per channel (R, G, B, A bytes).

#include <cstdint>
#include <memory>
#include <string>

class ImageProcessor {
public:
    virtual ~ImageProcessor() = default;

    virtual std::string apiName() const = 0;     // e.g. "Vulkan 1.3"
    virtual std::string deviceName() const = 0;  // e.g. "AMD Radeon RX 7800"

    // True for software implementations that run on the CPU (llvmpipe, WARP).
    virtual bool runsOnCpu() const = 0;

    // Throw std::runtime_error on failure.
    virtual void setImage(const uint8_t* rgba, uint32_t width, uint32_t height) = 0;

    // Returns GPU time in milliseconds, or a negative value if not measured.
    virtual double apply(int addR, int addG, int addB, uint8_t* outRgba) = 0;
};

// Tries the backends available on this platform in order of preference and
// returns the first one that works on a real GPU. If every working backend
// runs on the CPU, returns the first of those.
//
// The environment variable RGB_ADDER_BACKEND (vulkan, opengl, metal, d3d11)
// forces one backend, e.g. to test the OpenGL path on a Vulkan machine.
//
// `log`, if given, receives a human-readable account of what was tried.
// Throws std::runtime_error if no backend works.
std::unique_ptr<ImageProcessor> createImageProcessor(std::string* log = nullptr);
