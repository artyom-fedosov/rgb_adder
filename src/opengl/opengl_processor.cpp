// OpenGL 4.3 backend: the fallback on Linux and FreeBSD when Vulkan isn't
// usable (no Vulkan driver, a GPU older than Vulkan 1.3, or Vulkan only
// available as a CPU implementation while OpenGL reaches the real GPU).
//
// OpenGL needs a "context" before any GL call works, and creating one is
// platform-specific (EGL, GLX...). Qt does that part: QOpenGLContext +
// QOffscreenSurface (an invisible surface, since we never draw to a window).
// Qt also loads the GL function pointers (QOpenGLFunctions_4_3_Core). All the
// GPU work below is plain OpenGL.
//
//   Vulkan                                   OpenGL
//   instance + device + queue                one context, made "current" on this thread
//   VkImage + memory + view                  glTexStorage2D (driver manages memory)
//   staging buffer + copy + barriers         glTexSubImage2D / glGetTexImage
//   pipeline + layouts                       program (glCreateProgram / glLinkProgram)
//   descriptor sets                          glBindImageTexture (image units)
//   push constants                           glUniform4i
//   pipeline barrier                         glMemoryBarrier (only for incoherent
//                                            image writes; the rest is automatic)
//   validation layer                         debug context + QOpenGLDebugLogger

#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLDebugLogger>
#include <QOpenGLFunctions_4_3_Core>
#include <QOpenGLVersionFunctionsFactory>
#include <QSurfaceFormat>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>

#include "../image_processor.h"
#include "add_rgb_gl.h"  // generated: GLSL source of shaders/add_rgb_gl.comp

namespace {

constexpr GLuint kWorkgroupSize = 16;  // must match local_size_x/y in the shader

#ifdef NDEBUG
constexpr bool kDebugContext = false;
#else
constexpr bool kDebugContext = true;
#endif

class OpenGLImageProcessor final : public ImageProcessor {
public:
    OpenGLImageProcessor() {
        // 1. Ask for an OpenGL 4.3 core profile context (compute shaders are 4.3+).
        QSurfaceFormat format;
        format.setRenderableType(QSurfaceFormat::OpenGL);
        format.setVersion(4, 3);
        format.setProfile(QSurfaceFormat::CoreProfile);
        if (kDebugContext) format.setOption(QSurfaceFormat::DebugContext);

        context_ = std::make_unique<QOpenGLContext>();
        context_->setFormat(format);
        if (!context_->create()) throw std::runtime_error("Could not create an OpenGL context");
        // The driver may return a lower version than requested: check.
        const QSurfaceFormat got = context_->format();
        if (context_->isOpenGLES() || got.version() < qMakePair(4, 3))
            throw std::runtime_error("OpenGL 4.3 is required, the driver offers " +
                                     std::string(context_->isOpenGLES() ? "OpenGL ES " : "OpenGL ") +
                                     std::to_string(got.majorVersion()) + "." +
                                     std::to_string(got.minorVersion()));

        // 2. An invisible surface to make the context current on.
        surface_ = std::make_unique<QOffscreenSurface>();
        surface_->setFormat(got);
        surface_->create();
        if (!surface_->isValid()) throw std::runtime_error("Could not create an offscreen surface");
        makeCurrent();

        // 3. Load the GL 4.3 function pointers.
        gl_ = QOpenGLVersionFunctionsFactory::get<QOpenGLFunctions_4_3_Core>(context_.get());
        if (!gl_ || !gl_->initializeOpenGLFunctions())
            throw std::runtime_error("Could not load OpenGL 4.3 functions");

        apiName_ = "OpenGL " + std::to_string(got.majorVersion()) + "." + std::to_string(got.minorVersion());
        deviceName_ = reinterpret_cast<const char*>(gl_->glGetString(GL_RENDERER));
        // Mesa's software renderers run on the CPU.
        for (const char* sw : {"llvmpipe", "softpipe", "Software Rasterizer"})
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

        // Timestamp queries measure GPU time, if the driver has a GPU timer.
        GLint timerBits = 0;
        gl_->glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &timerBits);
        if (timerBits > 0) gl_->glGenQueries(2, queries_);
        checkError("initialization");
    }

    ~OpenGLImageProcessor() override {
        if (!context_ || !gl_ || !context_->makeCurrent(surface_.get())) return;
        deleteTextures();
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

        if (queries_[0]) gl_->glQueryCounter(queries_[0], GL_TIMESTAMP);
        gl_->glDispatchCompute((width_ + kWorkgroupSize - 1) / kWorkgroupSize,
                               (height_ + kWorkgroupSize - 1) / kWorkgroupSize, 1);
        if (queries_[0]) gl_->glQueryCounter(queries_[1], GL_TIMESTAMP);

        // OpenGL synchronizes almost everything for you, but writes through
        // imageStore() are "incoherent": you must say which later operation
        // will read them. Here, reading the texture back with glGetTexImage.
        gl_->glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);

        // Read back. This waits until the GPU has finished.
        gl_->glBindTexture(GL_TEXTURE_2D, dst_);
        gl_->glPixelStorei(GL_PACK_ALIGNMENT, 4);
        gl_->glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, outRgba);
        gl_->glBindTexture(GL_TEXTURE_2D, 0);
        gl_->glUseProgram(0);

        double ms = -1.0;
        if (queries_[0]) {
            GLuint64 t0 = 0, t1 = 0;
            gl_->glGetQueryObjectui64v(queries_[0], GL_QUERY_RESULT, &t0);
            gl_->glGetQueryObjectui64v(queries_[1], GL_QUERY_RESULT, &t1);
            ms = double(t1 - t0) / 1e6;  // nanoseconds -> milliseconds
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

    void createProgram() {
        GLuint shader = gl_->glCreateShader(GL_COMPUTE_SHADER);
        const GLchar* source = reinterpret_cast<const GLchar*>(add_rgb_gl);
        const GLint length = GLint(add_rgb_gl_size);
        gl_->glShaderSource(shader, 1, &source, &length);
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
    QOpenGLFunctions_4_3_Core* gl_ = nullptr;  // owned by the context
    std::string apiName_, deviceName_;
    bool runsOnCpu_ = false;

    GLuint program_ = 0;
    GLuint queries_[2] = {0, 0};
    uint32_t width_ = 0, height_ = 0;
    GLuint src_ = 0, dst_ = 0;
};

}  // namespace

std::unique_ptr<ImageProcessor> createOpenGLProcessor() {
    return std::make_unique<OpenGLImageProcessor>();
}
