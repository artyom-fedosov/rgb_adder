// GPU RGB Adder
//
// Open an image, type numbers into the R, G and B fields, and a GPU compute
// shader adds them to every pixel (clamped to 0..255).
//
//   Qt (mainwindow.cpp)    -> window, file dialogs, input fields, display
//   ImageProcessor backend -> uploads the image to the GPU and runs the shader:
//       Linux, FreeBSD: src/vulkan/  + shaders/add_rgb.comp  (GLSL -> SPIR-V)
//                       or src/opengl/ + shaders/add_rgb_gl.comp (fallback)
//       macOS:          src/metal/   + shaders/add_rgb.metal (Metal Shading Language)
//       Windows:        src/d3d12/   + shaders/add_rgb.hlsl  (HLSL)
//
// Usage: rgb_adder [image]
// Set RGB_ADDER_BACKEND=vulkan|opengl|metal|d3d12 to force a backend.

#include <QApplication>
#include <QMessageBox>

#include <memory>
#include <stdexcept>

#include "image_processor.h"
#include "mainwindow.h"

int main(int argc, char** argv) {
    QApplication app(argc, argv);

    std::unique_ptr<ImageProcessor> gpu;
    std::string gpuLog;
    try {
        gpu = createImageProcessor(&gpuLog);
    } catch (const std::exception& e) {
        QMessageBox::critical(nullptr, "GPU initialization failed", e.what());
        return 1;
    }

    MainWindow window(std::move(gpu), QString::fromStdString(gpuLog));
    window.show();
    if (argc > 1) window.openFile(QString::fromLocal8Bit(argv[1]));
    return app.exec();
}
