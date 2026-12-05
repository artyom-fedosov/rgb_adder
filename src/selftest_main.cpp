// rgb_adder_selftest: checks the GPU backend without the GUI (see selftest.h).
// CI runs it on every desktop platform; `ctest` runs it too.
//
// Exit codes: 0 = all results correct, 1 = wrong results or a GPU error,
//             77 = no usable GPU backend on this machine (test skipped).

#include <QGuiApplication>

#include <cstdio>

#include "selftest.h"

int main(int argc, char** argv) {
    // The OpenGL backend needs a QGuiApplication to create its context.
    QGuiApplication app(argc, argv);
    return runSelfTest([](const std::string& line) { std::printf("%s\n", line.c_str()); });
}
