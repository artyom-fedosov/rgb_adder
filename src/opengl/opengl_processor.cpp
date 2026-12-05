// OpenGL backend, in two flavors from one code path:
//   - desktop OpenGL 4.3: the fallback on Linux and FreeBSD when Vulkan isn't
//     usable (no Vulkan driver, a GPU older than Vulkan 1.3, or Vulkan only
//     available as a CPU implementation while OpenGL reaches the real GPU);
//   - OpenGL ES 3.1: the fallback on Android, where phones have OpenGL ES
//     instead of desktop OpenGL.
// Both versions added compute shaders, and the calls used here exist in both.
//
// OpenGL needs a "context" before any GL call works, and creating one is
// platform-specific (EGL, GLX...). Qt does that part: QOpenGLContext +
// QOffscreenSurface (an invisible surface, since we never draw to a window).
// Qt also loads the GL function pointers (QOpenGLExtraFunctions = the
// functions of OpenGL ES 3.x, which desktop GL 4.3 has too). All the GPU work
// below is plain OpenGL.
//
//   Vulkan                                   OpenGL
//   instance + device + queue                one context, made "current" on this thread
//   VkImage + memory + view                  glTexStorage2D (driver manages memory)
//   staging buffer + copy + barriers         glTexSubImage2D / glReadPixels
//   pipeline + layouts                       program (glCreateProgram / glLinkProgram)
//   descriptor sets                          glBindImageTexture (image units)
//   push constants                           glUniform4i
//   pipeline barrier                         glMemoryBarrier (only for incoherent
//                                            image writes; the rest is automatic)
//   validation layer                         debug context + QOpenGLDebugLogger

#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLDebugLogger>
#include <QOpenGLExtraFunctions>
#include <QSurfaceFormat>

#ifdef Q_OS_ANDROID
// Qt for Android includes only the OpenGL ES 2.0 header; the ES 3.1 one adds
// the constants used here (compute shaders, integer textures, image units).
// Khronos headers guard each version's part, so the two can be combined.
#include <GLES3/gl31.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "../image_processor.h"
#include "add_rgb_gl.h"  // generated: GLSL source of shaders/add_rgb_gl.comp

// Timer-query constants: core in desktop GL, an extension in GL ES
// (GL_EXT_disjoint_timer_query) with the same values.
#ifndef GL_TIMESTAMP
#define GL_TIMESTAMP 0x8E28
#endif
#ifndef GL_QUERY_COUNTER_BITS
#define GL_QUERY_COUNTER_BITS 0x8864
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#endif
#ifndef GL_GPU_DISJOINT_EXT
#define GL_GPU_DISJOINT_EXT 0x8FBB
#endif

namespace {

constexpr GLuint kWorkgroupSize = 16;  // must match local_size_x/y in the shader

#ifdef NDEBUG
constexpr bool kDebugContext = false;
#else
constexpr bool kDebugContext = true;
#endif

// Timestamp functions are not in QOpenGLExtraFunctions (GL ES 3.x core has
// none), so they are looked up by name.
using QueryCounterFn = void (QOPENGLF_APIENTRYP)(GLuint id, GLenum target);
using GetQueryObjectui64vFn = void (QOPENGLF_APIENTRYP)(GLuint id, GLenum pname, quint64* params);
using GetQueryivFn = void (QOPENGLF_APIENTRYP)(GLenum target, GLenum pname, GLint* params);

class OpenGLImageProcessor final : public ImageProcessor {
public:
    OpenGLImageProcessor() {
        // 1. Ask for a context that can run compute shaders: OpenGL 4.3 core
        //    profile, or OpenGL ES 3.1 where Qt uses GL ES (Android).
        //    RGB_ADDER_GLES=1 asks for GL ES on desktops too (Mesa has it),
        //    to test the Android code path on a PC.
        es_ = QOpenGLContext::openGLModuleType() == QOpenGLContext::LibGLES ||
              qEnvironmentVariableIntValue("RGB_ADDER_GLES") != 0;
        QSurfaceFormat format;
        if (es_) {
            format.setRenderableType(QSurfaceFormat::OpenGLES);
            format.setVersion(3, 1);
        } else {
            format.setRenderableType(QSurfaceFormat::OpenGL);
            format.setVersion(4, 3);
            format.setProfile(QSurfaceFormat::CoreProfile);
        }
        if (kDebugContext) format.setOption(QSurfaceFormat::DebugContext);

        context_ = std::make_unique<QOpenGLContext>();
        context_->setFormat(format);
        if (!context_->create()) throw std::runtime_error("Could not create an OpenGL context");
        // The driver may return a lower version than requested: check.
        const QSurfaceFormat got = context_->format();
        es_ = context_->isOpenGLES();
        const auto needed = es_ ? qMakePair(3, 1) : qMakePair(4, 3);
        if (got.version() < needed)
            throw std::runtime_error(std::string(es_ ? "OpenGL ES 3.1" : "OpenGL 4.3") +
                                     " is required, the driver offers " +
                                     (es_ ? "OpenGL ES " : "OpenGL ") +
                                     std::to_string(got.majorVersion()) + "." +
                                     std::to_string(got.minorVersion()));

        // 2. An invisible surface to make the context current on.
        surface_ = std::make_unique<QOffscreenSurface>();
        surface_->setFormat(got);
        surface_->create();
        if (!surface_->isValid()) throw std::runtime_error("Could not create an offscreen surface");
        makeCurrent();

        // 3. The function pointers (owned by the context).
        gl_ = context_->extraFunctions();

        apiName_ = std::string(es_ ? "OpenGL ES " : "OpenGL ") +
                   std::to_string(got.majorVersion()) + "." + std::to_string(got.minorVersion());
        deviceName_ = reinterpret_cast<const char*>(gl_->glGetString(GL_RENDERER));
        // Software renderers run on the CPU: Mesa's, and SwiftShader (Android emulator).
        for (const char* sw : {"llvmpipe", "softpipe", "Software Rasterizer", "SwiftShader"})
            if (deviceName_.find(sw) != std::string::npos) runsOnCpu_ = true;

        // 4. Debug messages: OpenGL's answer to the Vulkan validation layer.
        //    Synchronous logging reports each message inside the call that caused it.
        if (kDebugContext) {
            logger_ = std::make_unique<QOpenGLDebugLogger>();
            if (logger_->initialize()) {
                QObject::connect(logger_.get(), &QOpenGLDebugLogger::messageLogged,
                                 [](const QOpenGLDebugMessage& m) {
                                     if (m.severity() != QOpenGLDebugMessage::NotificationSeverity)
                                         std::fprintf(stderr, "[gl debug] %s\n", qPrintable(m.message()));
                                 });
                logger_->startLogging(QOpenGLDebugLogger::SynchronousLogging);
            }
        }

        createProgram();
        gl_->glGenFramebuffers(1, &readFramebuffer_);
        setUpTimer();
        checkError("initialization");
    }

    ~OpenGLImageProcessor() override {
        if (!context_ || !gl_ || !context_->makeCurrent(surface_.get())) return;
        deleteTextures();
        if (readFramebuffer_) gl_->glDeleteFramebuffers(1, &readFramebuffer_);
        if (queries_[0]) gl_->glDeleteQueries(2, queries_);
        if (program_) gl_->glDeleteProgram(program_);
        logger_.reset();  // needs the context, so before doneCurrent()
        context_->doneCurrent();
    }

    std::string apiName() const override { return apiName_; }
    std::string deviceName() const override { return deviceName_; }
    bool runsOnCpu() const override { return runsOnCpu_; }

    void setImage(const uint8_t* rgba, uint32_t width, uint32_t height) override {
        makeCurrent();
        GLint maxSize = 0;
        gl_->glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
        if (width == 0 || height == 0 || width > GLuint(maxSize) || height > GLuint(maxSize))
            throw std::runtime_error("Image size " + std::to_string(width) + "x" +
                                     std::to_string(height) + " is not supported (max " +
                                     std::to_string(maxSize) + " per side on this device)");
        deleteTextures();
        width_ = width;
        height_ = height;

        src_ = createTexture();
        dst_ = createTexture();

        // Upload. GL copies from our pointer before returning; the driver
        // does the staging and synchronization Vulkan made us write by hand.
        // GL_RGBA_INTEGER: the data are integers for an integer texture.
        gl_->glBindTexture(GL_TEXTURE_2D, src_);
        gl_->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl_->glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GLsizei(width), GLsizei(height),
                             GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, rgba);
        gl_->glBindTexture(GL_TEXTURE_2D, 0);

        // To read the result back, dst is attached to a framebuffer:
        // glReadPixels reads from framebuffers (GL ES has no glGetTexImage).
        gl_->glBindFramebuffer(GL_FRAMEBUFFER, readFramebuffer_);
        gl_->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst_, 0);
        const GLenum status = gl_->glCheckFramebufferStatus(GL_FRAMEBUFFER);
        gl_->glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (status != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("The result texture can't be read back (framebuffer status " +
                                     std::to_string(status) + ")");
        checkError("setImage");
    }

    double apply(int addR, int addG, int addB, uint8_t* outRgba) override {
        if (!src_) throw std::runtime_error("No image loaded");
        makeCurrent();

        gl_->glUseProgram(program_);
        gl_->glUniform4i(0, addR, addG, addB, 0);  // layout(location = 0) uniform ivec4 offset
        // Attach the textures to image units 0 and 1 = layout(binding = 0/1).
        gl_->glBindImageTexture(0, src_, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8UI);
        gl_->glBindImageTexture(1, dst_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8UI);

        if (queries_[0]) {
            if (es_) gl_->glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint_);  // resets the flag
            queryCounter_(queries_[0], GL_TIMESTAMP);
        }
        gl_->glDispatchCompute((width_ + kWorkgroupSize - 1) / kWorkgroupSize,
                               (height_ + kWorkgroupSize - 1) / kWorkgroupSize, 1);
        if (queries_[0]) queryCounter_(queries_[1], GL_TIMESTAMP);

        // OpenGL synchronizes almost everything for you, but writes through
        // imageStore() are "incoherent": you must say which later operation
        // will read them. Here: glReadPixels through a framebuffer.
        gl_->glMemoryBarrier(GL_FRAMEBUFFER_BARRIER_BIT);
        gl_->glUseProgram(0);

        readResult(outRgba);  // waits until the GPU has finished

        double ms = -1.0;
        if (queries_[0]) {
            quint64 t0 = 0, t1 = 0;
            getQueryObjectui64v_(queries_[0], GL_QUERY_RESULT, &t0);
            getQueryObjectui64v_(queries_[1], GL_QUERY_RESULT, &t1);
            // GL ES: if the GPU was "disjoint" (e.g. changed clocks), the
            // numbers are meaningless.
            if (es_) gl_->glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint_);
            if (!disjoint_) ms = double(t1 - t0) / 1e6;  // nanoseconds -> milliseconds
        }
        checkError("apply");
        return ms;
    }

private:
    void makeCurrent() {
        if (!context_->makeCurrent(surface_.get()))
            throw std::runtime_error("Could not make the OpenGL context current");
    }

    void checkError(const char* where) {
        GLenum err = gl_->glGetError();
        if (err != GL_NO_ERROR) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "OpenGL error 0x%04X in %s", err, where);
            throw std::runtime_error(buf);
        }
    }

    void readResult(uint8_t* outRgba) {
        gl_->glBindFramebuffer(GL_FRAMEBUFFER, readFramebuffer_);
        gl_->glPixelStorei(GL_PACK_ALIGNMENT, 4);
        const GLsizei w = GLsizei(width_), h = GLsizei(height_);
        // Reading an integer texture as bytes is always allowed in desktop GL.
        // GL ES only guarantees 32-bit integers (GL_UNSIGNED_INT) and lets the
        // driver offer one more format; use bytes if it offers them.
        GLint format = 0, type = 0;
        if (es_) {
            gl_->glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &format);
            gl_->glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &type);
        }
        if (!es_ || (format == GL_RGBA_INTEGER && type == GL_UNSIGNED_BYTE)) {
            gl_->glReadPixels(0, 0, w, h, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, outRgba);
        } else {
            std::vector<GLuint> wide(size_t(w) * size_t(h) * 4);
            gl_->glReadPixels(0, 0, w, h, GL_RGBA_INTEGER, GL_UNSIGNED_INT, wide.data());
            for (size_t i = 0; i < wide.size(); ++i) outRgba[i] = uint8_t(wide[i]);
        }
        gl_->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void setUpTimer() {
        // GPU timestamps: core in desktop GL 3.3+, an optional extension in GL ES.
        const char* suffix = "";
        if (es_) {
            if (!context_->hasExtension("GL_EXT_disjoint_timer_query")) return;
            suffix = "EXT";
        }
        auto resolve = [&](const char* name) {
            return context_->getProcAddress(QByteArray(name) + suffix);
        };
        queryCounter_ = reinterpret_cast<QueryCounterFn>(resolve("glQueryCounter"));
        getQueryObjectui64v_ =
            reinterpret_cast<GetQueryObjectui64vFn>(resolve("glGetQueryObjectui64v"));
        auto getQueryiv = reinterpret_cast<GetQueryivFn>(resolve("glGetQueryiv"));
        if (!queryCounter_ || !getQueryObjectui64v_ || !getQueryiv) return;
        GLint timerBits = 0;
        getQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &timerBits);
        if (timerBits > 0) gl_->glGenQueries(2, queries_);
        gl_->glGetError();  // a driver without a timer may have flagged an error
    }

    void createProgram() {
        // The shader file has no #version line: it's chosen here, because
        // desktop GL and GL ES need different ones. GL ES also requires a
        // precision for integer and image types.
        const std::string header = es_ ? "#version 310 es\n"
                                         "precision highp int;\n"
                                         "precision highp uimage2D;\n"
                                       : "#version 430 core\n";
        const GLchar* sources[] = {header.c_str(), reinterpret_cast<const GLchar*>(add_rgb_gl)};
        const GLint lengths[] = {GLint(header.size()), GLint(add_rgb_gl_size)};

        GLuint shader = gl_->glCreateShader(GL_COMPUTE_SHADER);
        gl_->glShaderSource(shader, 2, sources, lengths);
        gl_->glCompileShader(shader);  // the driver compiles GLSL at run time
        GLint ok = 0;
        gl_->glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            std::string log = infoLog(shader, false);
            gl_->glDeleteShader(shader);
            throw std::runtime_error("GLSL compile failed:\n" + log);
        }

        program_ = gl_->glCreateProgram();
        gl_->glAttachShader(program_, shader);
        gl_->glLinkProgram(program_);
        gl_->glDeleteShader(shader);  // the program keeps what it needs
        gl_->glGetProgramiv(program_, GL_LINK_STATUS, &ok);
        if (!ok) throw std::runtime_error("GLSL link failed:\n" + infoLog(program_, true));
    }

    std::string infoLog(GLuint object, bool isProgram) {
        GLint length = 0;
        if (isProgram) gl_->glGetProgramiv(object, GL_INFO_LOG_LENGTH, &length);
        else           gl_->glGetShaderiv(object, GL_INFO_LOG_LENGTH, &length);
        std::string log(size_t(std::max(length, 1)), '\0');
        if (isProgram) gl_->glGetProgramInfoLog(object, length, nullptr, log.data());
        else           gl_->glGetShaderInfoLog(object, length, nullptr, log.data());
        return log;
    }

    GLuint createTexture() {
        GLuint tex = 0;
        gl_->glGenTextures(1, &tex);
        gl_->glBindTexture(GL_TEXTURE_2D, tex);
        // Immutable storage: one mip level of 8-bit unsigned integer RGBA.
        gl_->glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8UI, GLsizei(width_), GLsizei(height_));
        // Integer textures can't be filtered; the default (mipmapped, linear)
        // filter would make the texture "incomplete" and unusable.
        gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl_->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl_->glBindTexture(GL_TEXTURE_2D, 0);
        return tex;
    }

    void deleteTextures() {
        for (GLuint* t : {&src_, &dst_})
            if (*t) { gl_->glDeleteTextures(1, t); *t = 0; }
    }

    std::unique_ptr<QOpenGLContext> context_;
    std::unique_ptr<QOffscreenSurface> surface_;
    std::unique_ptr<QOpenGLDebugLogger> logger_;
    QOpenGLExtraFunctions* gl_ = nullptr;  // owned by the context
    bool es_ = false;                      // OpenGL ES (Android) instead of desktop OpenGL
    std::string apiName_, deviceName_;
    bool runsOnCpu_ = false;

    GLuint program_ = 0;
    GLuint readFramebuffer_ = 0;
    GLuint queries_[2] = {0, 0};  // 0 = no GPU timer
    GLint disjoint_ = 0;
    QueryCounterFn queryCounter_ = nullptr;
    GetQueryObjectui64vFn getQueryObjectui64v_ = nullptr;
    uint32_t width_ = 0, height_ = 0;
    GLuint src_ = 0, dst_ = 0;
};

}  // namespace

std::unique_ptr<ImageProcessor> createOpenGLProcessor() {
    return std::make_unique<OpenGLImageProcessor>();
}
