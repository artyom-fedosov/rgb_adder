#include "selftest.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <random>
#include <vector>

#include "image_processor.h"

int runSelfTest(const std::function<void(const std::string&)>& print) {
    std::unique_ptr<ImageProcessor> gpu;
    std::string log;
    try {
        gpu = createImageProcessor(&log);
    } catch (const std::exception& e) {
        print(std::string("SKIP: ") + e.what());
        return kSelfTestSkipped;
    }
#ifdef __ANDROID__
    // Android shows no stderr, where createImageProcessor() reports what it
    // tried; show it here instead.
    for (size_t start = 0, end; start < log.size(); start = end + 1) {
        end = log.find('\n', start);
        if (end == std::string::npos) end = log.size();
        if (end > start) print("[gpu] " + log.substr(start, end - start));
    }
#endif
    print("Backend: " + gpu->apiName() + " on " + gpu->deviceName() +
          (gpu->runsOnCpu() ? " (CPU)" : ""));

    // 1x1 and odd sizes test the shader's bounds check and the row padding
    // some APIs use for copies (e.g. D3D12 rows are padded to 256 bytes).
    const struct { uint32_t w, h; } sizes[] = {{1, 1}, {333, 77}, {640, 480}, {1920, 1080}};
    const struct { int r, g, b; } offsets[] = {{0, 0, 0}, {50, -30, 255}, {-255, 7, -1}, {17, 17, 17}};

    std::mt19937 rng(12345);
    int failures = 0;
    char line[160];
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
                int n = std::snprintf(line, sizeof(line), "  %4ux%-4u  +(%4d,%4d,%4d)  %s",
                                      size.w, size.h, o.r, o.g, o.b, wrong ? "FAIL" : "ok");
                if (wrong)
                    n += std::snprintf(line + n, sizeof(line) - size_t(n),
                                       " (%zu of %zu bytes wrong)", wrong, bytes);
                if (ms >= 0) std::snprintf(line + n, sizeof(line) - size_t(n), "  shader %.3f ms", ms);
                print(line);
                if (wrong) ++failures;
            }
        }
    } catch (const std::exception& e) {
        print(std::string("ERROR: ") + e.what());
        return 1;
    }

    print(failures ? "FAILED: " + std::to_string(failures) + " case(s)" : std::string("ALL OK"));
    return failures ? 1 : 0;
}
