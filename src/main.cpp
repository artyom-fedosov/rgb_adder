// GPU RGB Adder
//
// Open an image, choose numbers for R, G and B, and a GPU compute shader adds
// them to every pixel (clamped to 0..255).
//
//   Qt Quick (qml/Main.qml) -> window, file dialogs, sliders, display
//   AppController           -> connects the QML window to the GPU backend
//   ImageProcessor backend  -> uploads the image to the GPU and runs the shader:
//       Linux, FreeBSD: src/vulkan/  + shaders/add_rgb.comp  (GLSL -> SPIR-V)
//                       or src/opengl/ + shaders/add_rgb_gl.comp (fallback)
//       Android:        the same two (OpenGL ES 3.1 as the fallback)
//       macOS:          src/metal/   + shaders/add_rgb.metal (Metal Shading Language)
//       Windows:        src/d3d12/   + shaders/add_rgb.hlsl  (HLSL)
//
// Usage: rgb_adder [options] [image]
//   --backend=NAME   use this GPU backend (vulkan, opengl, metal, d3d12); the
//                    same as setting RGB_ADDER_BACKEND=NAME
//   --selftest       run the GPU self-test instead of the UI (see selftest.h);
//                    used on Android, where it must run inside the app
//   --check-ui       load the UI, fail on any QML warning, quit after a moment
//   --screenshot=F   with --check-ui: save the window as image file F
//   --offsets=R,G,B  start with these values, e.g. --offsets=50,0,-50
//   --size=WxH       window size (e.g. 400x800 to try the phone layout)
//   --software-ui    draw the window on the CPU (Qt Quick's software
//                    renderer), to rule out GPU driver problems in the UI
//
// On Android, where apps have no command line, the same options come from the
// "rgb_adder_args" intent extra:
//   adb shell am start -n <activity> -e rgb_adder_args '--selftest --backend=opengl'
// (Qt's own "applicationArguments" extra is ignored in release builds.)

#include <QCommandLineParser>
#ifdef Q_OS_ANDROID
#include <QCoreApplication>  // QNativeInterface::QAndroidApplication
#include <QJniObject>
#include <QProcess>          // QProcess::splitCommand
#endif
#include <QDir>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>

#include "app_controller.h"
#include "image_processor.h"
#include "selftest.h"

namespace {

// Print one line of --selftest / --check-ui output where the user (or CI)
// can see it: stdout on desktops, logcat on Android (where stdout goes
// nowhere), with a prefix that packaging/android-test.sh looks for.
void printLine(const std::string& line) {
#ifdef Q_OS_ANDROID
    // Every line gets the prefix (logcat splits multi-line messages).
    for (const QString& part : QString::fromStdString(line).split('\n'))
        qInfo().noquote() << "RGBTEST" << part;
#else
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
#endif
}

#ifdef Q_OS_ANDROID
// The "rgb_adder_args" string extra of the Intent that started the activity.
QStringList androidIntentArguments() {
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid()) return {};
    QJniObject intent = activity.callObjectMethod("getIntent", "()Landroid/content/Intent;");
    if (!intent.isValid()) return {};
    QJniObject extra = intent.callObjectMethod(
        "getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;",
        QJniObject::fromString("rgb_adder_args").object<jstring>());
    return extra.isValid() ? QProcess::splitCommand(extra.toString()) : QStringList();
}
#endif

}  // namespace

int main(int argc, char** argv) {
    // Must be set before Qt starts, so it can't wait for QCommandLineParser.
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--software-ui") == 0) qputenv("QT_QUICK_BACKEND", "software");

    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName("rgb_adder");
    QGuiApplication::setApplicationDisplayName("GPU RGB Adder");

    QCommandLineParser parser;
    parser.addHelpOption();
    QCommandLineOption backendOpt("backend", "GPU backend to use.", "name");
    QCommandLineOption selftestOpt("selftest", "Run the GPU self-test.");
    QCommandLineOption checkUiOpt("check-ui", "Load the UI and quit; fail on QML warnings.");
    QCommandLineOption screenshotOpt("screenshot", "Save the window to a file (with --check-ui).", "file");
    QCommandLineOption offsetsOpt("offsets", "Values to add, e.g. 50,0,-50.", "R,G,B");
    QCommandLineOption sizeOpt("size", "Window size, e.g. 400x800.", "WxH");
    QCommandLineOption softwareUiOpt("software-ui", "Draw the window on the CPU.");
    parser.addOptions({backendOpt, selftestOpt, checkUiOpt, screenshotOpt, offsetsOpt, sizeOpt,
                       softwareUiOpt});
    parser.addPositionalArgument("image", "Image to open.");
    QStringList arguments = app.arguments();
#ifdef Q_OS_ANDROID
    arguments += androidIntentArguments();
#endif
    parser.process(arguments);

    if (parser.isSet(backendOpt))
        qputenv("RGB_ADDER_BACKEND", parser.value(backendOpt).toUtf8());

    if (parser.isSet(selftestOpt)) {
        const int code = runSelfTest(printLine);
        printLine("exit code " + std::to_string(code));
        return code;
    }

    // Pick the GPU backend. If none works, the UI shows why.
    std::unique_ptr<ImageProcessor> gpu;
    std::string gpuLog;
    QString gpuError;
    try {
        gpu = createImageProcessor(&gpuLog);
    } catch (const std::exception& e) {
        gpuError = QString::fromUtf8(e.what());
    }
    AppController controller(std::move(gpu), QString::fromStdString(gpuLog), gpuError);

    QQmlApplicationEngine engine;
    int qmlWarnings = 0;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, [&](const QList<QQmlError>& list) {
        for (const QQmlError& e : list)
            std::fprintf(stderr, "QML warning: %s\n", e.toString().toUtf8().constData());
        qmlWarnings += int(list.size());
    });
    engine.addImageProvider("rgb", new ImageProvider(&controller));  // engine takes ownership
    engine.addImportPath("qrc:/qt/qml");  // where qt_add_qml_module puts our module
    engine.setInitialProperties({{"controller", QVariant::fromValue(&controller)}});
    engine.load(QUrl("qrc:/qt/qml/RgbAdder/Main.qml"));
    if (engine.rootObjects().isEmpty()) return 1;
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());

    if (parser.isSet(sizeOpt) && window) {
        const QStringList wh = parser.value(sizeOpt).split('x');
        if (wh.size() == 2) window->resize(wh[0].toInt(), wh[1].toInt());
    }
    if (parser.isSet(offsetsOpt)) {
        const QStringList rgb = parser.value(offsetsOpt).split(',');
        if (rgb.size() == 3) {
            controller.setAddR(rgb[0].toInt());
            controller.setAddG(rgb[1].toInt());
            controller.setAddB(rgb[2].toInt());
        }
    }
    if (!parser.positionalArguments().isEmpty())
        controller.openFile(QUrl::fromUserInput(parser.positionalArguments().first(),
                                                QDir::currentPath(), QUrl::AssumeLocalFile));

    if (parser.isSet(checkUiOpt)) {
        // Give the window time to lay out and render, then check and quit.
        QTimer::singleShot(1500, &app, [&] {
            if (window && parser.isSet(screenshotOpt))
                window->grabWindow().save(parser.value(screenshotOpt));
            const int code = qmlWarnings == 0 ? 0 : 1;
            printLine(controller.gpuLog().trimmed().toStdString());
            printLine("check-ui: " + controller.gpuInfo().toStdString() + ", " +
                      std::to_string(qmlWarnings) + " QML warning(s)");
            printLine("exit code " + std::to_string(code));
            app.exit(code);
        });
    }
    return app.exec();
}
