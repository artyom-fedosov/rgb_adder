// Chooses a GPU backend at run time (see image_processor.h).

#include "image_processor.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <vector>

// Each backend defines its own factory function. CMake sets RGB_ADDER_HAVE_*
// for the backends it compiles on this platform.
#ifdef RGB_ADDER_HAVE_VULKAN
std::unique_ptr<ImageProcessor> createVulkanProcessor();
#endif
#ifdef RGB_ADDER_HAVE_OPENGL
std::unique_ptr<ImageProcessor> createOpenGLProcessor();
#endif
#ifdef RGB_ADDER_HAVE_METAL
std::unique_ptr<ImageProcessor> createMetalProcessor();
#endif
#ifdef RGB_ADDER_HAVE_D3D12
std::unique_ptr<ImageProcessor> createD3D12Processor();
#endif

namespace {

struct Backend {
    const char* id;  // value for RGB_ADDER_BACKEND
    std::unique_ptr<ImageProcessor> (*create)();
};

// In order of preference.
const std::vector<Backend>& backends() {
    static const std::vector<Backend> list = {
#ifdef RGB_ADDER_HAVE_VULKAN
        {"vulkan", createVulkanProcessor},
#endif
#ifdef RGB_ADDER_HAVE_OPENGL
        {"opengl", createOpenGLProcessor},
#endif
#ifdef RGB_ADDER_HAVE_METAL
        {"metal", createMetalProcessor},
#endif
#ifdef RGB_ADDER_HAVE_D3D12
        {"d3d12", createD3D12Processor},
#endif
    };
    return list;
}

std::string lowercase(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

}  // namespace

std::unique_ptr<ImageProcessor> createImageProcessor(std::string* log) {
    std::string report;
    auto note = [&](const std::string& line) {
        std::fprintf(stderr, "[gpu] %s\n", line.c_str());
        report += line + "\n";
    };

    const char* env = std::getenv("RGB_ADDER_BACKEND");
    const std::string forced = env ? lowercase(env) : std::string();
    if (!forced.empty()) note("RGB_ADDER_BACKEND=" + forced);

    std::unique_ptr<ImageProcessor> cpuFallback;  // first working CPU-only backend
    std::string available;
    for (const Backend& backend : backends()) {
        available += std::string(available.empty() ? "" : ", ") + backend.id;
        if (!forced.empty() && forced != backend.id) continue;

        std::unique_ptr<ImageProcessor> p;
        try {
            p = backend.create();
        } catch (const std::exception& e) {
            note(std::string(backend.id) + ": not usable: " + e.what());
            continue;
        }

        const std::string what = p->apiName() + " on " + p->deviceName();
        if (!p->runsOnCpu() || !forced.empty()) {
            note("using " + what);
            if (log) *log = report;
            return p;
        }
        // A CPU implementation works, but another API may reach a real GPU.
        note(what + " runs on the CPU; looking for a GPU backend");
        if (!cpuFallback) cpuFallback = std::move(p);
    }

    if (cpuFallback) {
        note("no GPU backend found; using " + cpuFallback->apiName() + " on " +
             cpuFallback->deviceName());
        if (log) *log = report;
        return cpuFallback;
    }
    if (!forced.empty() && report.find(forced + ":") == std::string::npos)
        report += "Unknown backend \"" + forced + "\". Available: " + available + "\n";
    throw std::runtime_error("No usable GPU API.\n\n" + report);
}
