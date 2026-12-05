#include "app_controller.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>

#include <algorithm>
#include <stdexcept>

namespace {

// A file:// URL becomes a normal path. Anything else (Android's content://
// URLs from the system file picker) stays a URL string, which QFile on
// Android knows how to open.
QString pathFromUrl(const QUrl& url) {
    return url.isLocalFile() ? url.toLocalFile() : url.toString();
}

}  // namespace

AppController::AppController(std::unique_ptr<ImageProcessor> gpu, QString gpuLog,
                             QString gpuError, QObject* parent)
    : QObject(parent), gpu_(std::move(gpu)), gpuLog_(std::move(gpuLog)),
      gpuError_(std::move(gpuError)) {
    // Re-run the shader shortly after the values stop changing.
    debounce_.setSingleShot(true);
    debounce_.setInterval(15);
    connect(&debounce_, &QTimer::timeout, this, &AppController::process);
}

QString AppController::apiName() const {
    return gpu_ ? QString::fromStdString(gpu_->apiName()) : QString();
}

QString AppController::gpuInfo() const {
    if (!gpu_) return tr("No GPU");
    return tr("%1 on %2%3").arg(QString::fromStdString(gpu_->apiName()),
                                QString::fromStdString(gpu_->deviceName()),
                                gpu_->runsOnCpu() ? tr(" (CPU)") : QString());
}

QStringList AppController::openNameFilters() const {
    QStringList patterns;
    for (const QByteArray& fmt : QImageReader::supportedImageFormats())
        patterns << "*." + QString::fromLatin1(fmt);
    return {tr("Images (%1)").arg(patterns.join(' ')), tr("All files (*)")};
}

void AppController::setAdd(int channel, int value) {
    value = std::clamp(value, -255, 255);
    if (add_[channel] == value) return;
    add_[channel] = value;
    emit offsetsChanged();
    debounce_.start();
}

void AppController::reset() {
    add_[0] = add_[1] = add_[2] = 0;
    emit offsetsChanged();
    debounce_.stop();
    process();
}

bool AppController::openFile(const QUrl& url) {
    if (!gpu_) return false;
    const QString path = pathFromUrl(url);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        emit errorOccurred(tr("Open image"), tr("Could not open %1:\n%2").arg(path, file.errorString()));
        return false;
    }
    QImageReader reader(&file);
    reader.setAutoTransform(true);  // honor EXIF rotation (phone photos)
    QImage img = reader.read();
    if (img.isNull()) {
        emit errorOccurred(tr("Open image"), tr("Could not read %1:\n%2").arg(path, reader.errorString()));
        return false;
    }
    // RGBA8888 = bytes R, G, B, A in memory: exactly what the GPU image expects.
    // A 32-bit format never has row padding, so the rows are tightly packed.
    img = img.convertToFormat(QImage::Format_RGBA8888);

    try {
        gpu_->setImage(img.constBits(), uint32_t(img.width()), uint32_t(img.height()));
    } catch (const std::exception& e) {
        emit errorOccurred(tr("GPU error"), QString::fromUtf8(e.what()));
        return false;
    }
    original_ = img;
    result_ = QImage(img.size(), QImage::Format_RGBA8888);
    // Android's content:// URLs don't end in a file name; QFileInfo then
    // gives whatever follows the last '/', which is good enough for a title.
    fileName_ = QFileInfo(url.isLocalFile() ? path : url.path()).fileName();
    ++imageId_;
    emit imageChanged();
    debounce_.stop();
    process();
    return true;
}

bool AppController::saveResult(const QUrl& url) {
    if (result_.isNull()) return false;
    const QString path = pathFromUrl(url);
    // The format comes from the file name; a content:// URL may not have one.
    QByteArray format = QFileInfo(url.path()).suffix().toLower().toLatin1();
    if (!QImageWriter::supportedImageFormats().contains(format)) format = "png";

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        emit errorOccurred(tr("Save result"), tr("Could not save %1:\n%2").arg(path, file.errorString()));
        return false;
    }
    QImageWriter writer(&file, format);
    if (!writer.write(result_)) {
        emit errorOccurred(tr("Save result"), tr("Could not save %1:\n%2").arg(path, writer.errorString()));
        return false;
    }
    return true;
}

void AppController::process() {
    if (original_.isNull()) return;
    const int r = add_[0], g = add_[1], b = add_[2];

    double gpuMs = 0;
    QElapsedTimer total;
    total.start();
    try {
        gpuMs = gpu_->apply(r, g, b, result_.bits());
    } catch (const std::exception& e) {
        emit errorOccurred(tr("GPU error"), QString::fromUtf8(e.what()));
        return;
    }
    const qint64 totalMs = total.elapsed();

    auto signedValue = [](int v) { return (v >= 0 ? "+" : "") + QString::number(v); };
    status_ = tr("%1 × %2 px  ·  R %3  G %4  B %5  ·  shader %6  ·  total %7 ms")
                  .arg(original_.width()).arg(original_.height())
                  .arg(signedValue(r), signedValue(g), signedValue(b),
                       gpuMs >= 0 ? QString::number(gpuMs, 'f', 2) + " ms" : tr("n/a"))
                  .arg(totalMs);

#ifndef NDEBUG
    // Debug builds: check the GPU's answer against a simple CPU loop.
    const uchar* in = original_.constBits();
    const uchar* out = result_.constBits();
    const int add[4] = {r, g, b, 0};
    const qsizetype n = qsizetype(original_.width()) * original_.height() * 4;
    qsizetype mismatches = 0;
    for (qsizetype i = 0; i < n; ++i)
        if (out[i] != std::clamp(int(in[i]) + add[i % 4], 0, 255)) ++mismatches;
    status_ += mismatches == 0 ? tr("  ·  CPU check: OK")
                               : tr("  ·  CPU check: %1 WRONG bytes").arg(mismatches);
#endif
    ++revision_;
    emit resultChanged();
}

QImage ImageProvider::requestImage(const QString& id, QSize* size, const QSize& requestedSize) {
    // id = "original/<n>" or "result/<n>"
    QImage image = id.startsWith(QLatin1String("result")) ? controller_->result()
                                                          : controller_->original();
    if (size) *size = image.size();
    if (!image.isNull() && requestedSize.isValid() && !requestedSize.isEmpty())
        image = image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return image;
}
