#pragma once

#include <QImage>
#include <QMainWindow>
#include <QWidget>

#include <memory>

#include "image_processor.h"

class QLabel;
class QPushButton;
class QSpinBox;
class QTimer;

// Shows a QImage scaled to fit, keeping its aspect ratio.
class ImageView : public QWidget {
public:
    explicit ImageView(QWidget* parent = nullptr);
    void setImage(const QImage& image);

protected:
    void paintEvent(QPaintEvent*) override;

private:
    QImage image_;
};

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    // gpuLog: how the backend was chosen (shown as a tooltip on the GPU label).
    explicit MainWindow(std::unique_ptr<ImageProcessor> gpu, const QString& gpuLog = {});

    bool openFile(const QString& path);     // load + upload to the GPU
    void setOffsets(int r, int g, int b);   // like typing into the fields
    QImage result() const { return result_; }

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private slots:
    void onOpen();
    void onSave();
    void onReset();
    void process();   // run the GPU compute shader with the current values

private:
    std::unique_ptr<ImageProcessor> gpu_;  // Vulkan, OpenGL, Metal or Direct3D 12
    QImage original_;   // RGBA8888
    QImage result_;     // RGBA8888, filled by the GPU

    QSpinBox* spinR_;
    QSpinBox* spinG_;
    QSpinBox* spinB_;
    QPushButton* saveButton_;
    ImageView* originalView_;
    ImageView* resultView_;
    QLabel* statusLabel_;
    QTimer* debounce_;  // coalesces fast spin-box changes into one GPU run
};
