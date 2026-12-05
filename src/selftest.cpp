// rgb_adder_selftest: checks the GPU backend without the GUI.
//
// Creates the backend the app would use (RGB_ADDER_BACKEND works here too),
// runs the compute shader on generated images of several sizes with several
// offsets, and compares every byte with a plain CPU calculation.
// CI runs this on every platform.
//
// Exit codes: 0 = all results correct, 1 = wrong results or a GPU error,
//             77 = no usable GPU backend on this machine (test skipped).

#include <QGuiApplication>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <random>
#include <vector>

#include "image_processor.h"

int main(int argc, char** argv) {
    // The OpenGL backend needs a QGuiApplication to create its context.
    QGuiApplication app(argc, argv);

    std::unique_ptr<ImageProcessor> gpu;
    try {
        gpu = createImageProcessor();
    } catch (const std::exception& e) {
        std::printf("SKIP: %s\n", e.what());
        return 77;
    }
    std::printf("Backend: %s on %s%s\n", gpu->apiName().c_str(), gpu->deviceName().c_str(),
                gpu->runsOnCpu() ? " (CPU)" : "");

    // 1x1 and odd sizes test the shader's bounds check and the row padding
    // some APIs use for copies (e.g. D3D12 rows are padded to 256 bytes).
    const struct { uint32_t w, h; } sizes[] = {{1, 1}, {333, 77}, {640, 480}, {1920, 1080}};
    const struct { int r, g, b; } offsets[] = {{0, 0, 0}, {50, -30, 255}, {-255, 7, -1}, {17, 17, 17}};

    std::mt19937 rng(12345);
    int failures = 0;
    try {
        for (const auto& size : sizes) {
            const size_t bytes = size_t(size.w) * size.h * 4;
            std::vector<uint8_t> in(bytes), out(bytes);
            for (uint8_t& v : in) v = uint8_t(rng());
            gpu->setImage(in.data(), size.w, size.h);

            for (const auto& o : offsets) {
                std::fill(out.begin(), out.end(), uint8_t(0xCD));  // catch missing writes
                const double ms = gpu->apply(o.r, o.g, o.b, out.data());
                const int add[4] = {o.r, o.g, o.b, 0};
                size_t wrong = 0;
                for (size_t i = 0; i < bytes; ++i)
                    if (out[i] != std::clamp(int(in[i]) + add[i % 4], 0, 255)) ++wrong;
                std::printf("  %4ux%-4u  +(%4d,%4d,%4d)  %s", size.w, size.h, o.r, o.g, o.b,
                            wrong ? "FAIL" : "ok");
                if (wrong) std::printf(" (%zu of %zu bytes wrong)", wrong, bytes);
                if (ms >= 0) std::printf("  shader %.3f ms", ms);
                std::printf("\n");
                if (wrong) ++failures;
            }
        }
    } catch (const std::exception& e) {
        std::printf("ERROR: %s\n", e.what());
        return 1;
    }

    std::printf(failures ? "FAILED: %d case(s)\n" : "ALL OK\n", failures);
    return failures ? 1 : 0;
}
