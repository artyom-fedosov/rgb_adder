#pragma once
// GPU self-test: runs the compute shader through a backend on generated
// images of several sizes and offsets, and compares every byte with a plain
// CPU calculation. Used by rgb_adder_selftest (desktop CI) and by
// `rgb_adder --selftest` (Android, where a test must run inside the app).

#include <functional>
#include <string>

class ImageProcessor;

// Exit codes, as used by ctest: 0 = all correct, 1 = wrong results or a GPU
// error, 77 = no usable GPU backend (test skipped).
constexpr int kSelfTestSkipped = 77;

// Creates the backend (createImageProcessor(), so RGB_ADDER_BACKEND works),
// tests it, and returns an exit code. `print` receives one line at a time.
int runSelfTest(const std::function<void(const std::string&)>& print);
