#pragma once
// The bridge between the QML user interface (qml/Main.qml) and the GPU
// backend. QML reads the properties below and calls the Q_INVOKABLE
// functions; C++ never touches the QML objects.
//
// The two images reach QML through ImageProvider: an Image item with
// source "image://rgb/result/7" asks it for the "result" image. The number
// (revision) changes with every new result, so QML knows to fetch it again.

#include <QImage>
#include <QObject>
#include <QQuickImageProvider>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <memory>

#include "image_processor.h"

class AppController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Created in main.cpp and passed to Main.qml")

    // The values added to each channel, -255..255.
    Q_PROPERTY(int addR READ addR WRITE setAddR NOTIFY offsetsChanged)
    Q_PROPERTY(int addG READ addG WRITE setAddG NOTIFY offsetsChanged)
    Q_PROPERTY(int addB READ addB WRITE setAddB NOTIFY offsetsChanged)

    Q_PROPERTY(bool hasImage READ hasImage NOTIFY imageChanged)
    Q_PROPERTY(QString fileName READ fileName NOTIFY imageChanged)
    Q_PROPERTY(int imageId READ imageId NOTIFY imageChanged)     // +1 per opened image
    Q_PROPERTY(int revision READ revision NOTIFY resultChanged)  // see above
    Q_PROPERTY(QString status READ status NOTIFY resultChanged)

    // GPU backend: empty gpuError means it works.
    Q_PROPERTY(QString apiName READ apiName CONSTANT)
    Q_PROPERTY(QString gpuInfo READ gpuInfo CONSTANT)   // "Vulkan 1.3 on ..."
    Q_PROPERTY(QString gpuLog READ gpuLog CONSTANT)     // how it was chosen
    Q_PROPERTY(QString gpuError READ gpuError CONSTANT)

    Q_PROPERTY(QStringList openNameFilters READ openNameFilters CONSTANT)

public:
    // gpu may be null: then gpuError says why.
    AppController(std::unique_ptr<ImageProcessor> gpu, QString gpuLog, QString gpuError,
                  QObject* parent = nullptr);

    int addR() const { return add_[0]; }
    int addG() const { return add_[1]; }
    int addB() const { return add_[2]; }
    void setAddR(int v) { setAdd(0, v); }
    void setAddG(int v) { setAdd(1, v); }
    void setAddB(int v) { setAdd(2, v); }

    bool hasImage() const { return !original_.isNull(); }
    QString fileName() const { return fileName_; }
    int imageId() const { return imageId_; }
    int revision() const { return revision_; }
    QString status() const { return status_; }
    QString apiName() const;
    QString gpuInfo() const;
    QString gpuLog() const { return gpuLog_; }
    QString gpuError() const { return gpuError_; }
    QStringList openNameFilters() const;

    QImage original() const { return original_; }
    QImage result() const { return result_; }

    // url: a file:// URL, or on Android the content:// URL the system file
    // picker returns. Errors are reported through errorOccurred().
    Q_INVOKABLE bool openFile(const QUrl& url);
    Q_INVOKABLE bool saveResult(const QUrl& url);
    Q_INVOKABLE void reset();

signals:
    void offsetsChanged();
    void imageChanged();
    void resultChanged();
    void errorOccurred(const QString& title, const QString& message);

private:
    void setAdd(int channel, int value);
    void process();  // run the GPU compute shader with the current values

    std::unique_ptr<ImageProcessor> gpu_;
    QString gpuLog_, gpuError_;
    int add_[3] = {0, 0, 0};
    QImage original_;  // RGBA8888
    QImage result_;    // RGBA8888, filled by the GPU
    QString fileName_;
    QString status_;
    int imageId_ = 0;
    int revision_ = 0;
    QTimer debounce_;  // coalesces fast value changes (slider drags) into one GPU run
};

// Serves "image://rgb/original/<n>" and "image://rgb/result/<n>" to QML.
class ImageProvider : public QQuickImageProvider {
public:
    explicit ImageProvider(const AppController* controller)
        : QQuickImageProvider(QQuickImageProvider::Image), controller_(controller) {}
    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override;

private:
    const AppController* controller_;
};
