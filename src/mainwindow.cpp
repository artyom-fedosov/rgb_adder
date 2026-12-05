#include "mainwindow.h"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImageReader>
#include <QImageWriter>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QSpinBox>
#include <QStatusBar>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>

// ---------------------------------------------------------------- ImageView

ImageView::ImageView(QWidget* parent) : QWidget(parent) {
    setMinimumSize(320, 240);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void ImageView::setImage(const QImage& image) {
    image_ = image;
    update();
}

void ImageView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), palette().color(QPalette::Dark));
    if (image_.isNull()) {
        p.setPen(palette().color(QPalette::BrightText));
        p.drawText(rect(), Qt::AlignCenter, tr("Open an image or drop one here"));
        return;
    }
    QSize s = image_.size().scaled(size(), Qt::KeepAspectRatio);
    QRect target(QPoint((width() - s.width()) / 2, (height() - s.height()) / 2), s);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(target, image_);
}

// --------------------------------------------------------------- MainWindow

namespace {
QSpinBox* makeChannelSpin(QWidget* parent) {
    auto* s = new QSpinBox(parent);
    s->setRange(-255, 255);
    s->setValue(0);
    s->setAccelerated(true);
    s->setMinimumWidth(80);
    return s;
}

QLabel* makeHeading(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setAlignment(Qt::AlignCenter);
    QFont f = l->font();
    f.setBold(true);
    l->setFont(f);
    return l;
}
}  // namespace

MainWindow::MainWindow(std::unique_ptr<ImageProcessor> gpu, const QString& gpuLog)
    : gpu_(std::move(gpu)) {
    setWindowTitle(tr("GPU RGB Adder"));
    setAcceptDrops(true);

    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);

    // --- controls row
    auto* controls = new QHBoxLayout;
    auto* openButton = new QPushButton(tr("Open image..."), central);
    saveButton_ = new QPushButton(tr("Save result..."), central);
    saveButton_->setEnabled(false);
    auto* resetButton = new QPushButton(tr("Reset"), central);
    spinR_ = makeChannelSpin(central);
    spinG_ = makeChannelSpin(central);
    spinB_ = makeChannelSpin(central);

    controls->addWidget(openButton);
    controls->addWidget(saveButton_);
    controls->addSpacing(24);
    controls->addWidget(new QLabel(tr("R +"), central));
    controls->addWidget(spinR_);
    controls->addWidget(new QLabel(tr("G +"), central));
    controls->addWidget(spinG_);
    controls->addWidget(new QLabel(tr("B +"), central));
    controls->addWidget(spinB_);
    controls->addWidget(resetButton);
    controls->addStretch();
    root->addLayout(controls);

    // --- before / after
    auto* images = new QGridLayout;
    originalView_ = new ImageView(central);
    resultView_ = new ImageView(central);
    images->addWidget(makeHeading(tr("Original"), central), 0, 0);
    images->addWidget(makeHeading(tr("Result (%1 compute shader)").arg(QString::fromStdString(gpu_->apiName())), central), 0, 1);
    images->addWidget(originalView_, 1, 0);
    images->addWidget(resultView_, 1, 1);
    images->setRowStretch(1, 1);
    root->addLayout(images, 1);

    setCentralWidget(central);

    statusLabel_ = new QLabel(this);
    statusBar()->addWidget(statusLabel_, 1);
    auto* gpuLabel = new QLabel(tr("%1 on %2%3").arg(QString::fromStdString(gpu_->apiName()),
                                                      QString::fromStdString(gpu_->deviceName()),
                                                      gpu_->runsOnCpu() ? tr(" (CPU)") : QString()),
                                this);
    gpuLabel->setToolTip(gpuLog.trimmed());
    statusBar()->addPermanentWidget(gpuLabel);

    // Re-run the shader shortly after the values stop changing.
    debounce_ = new QTimer(this);
    debounce_->setSingleShot(true);
    debounce_->setInterval(15);
    connect(debounce_, &QTimer::timeout, this, &MainWindow::process);
    for (QSpinBox* s : {spinR_, spinG_, spinB_})
        connect(s, &QSpinBox::valueChanged, debounce_, qOverload<>(&QTimer::start));

    connect(openButton, &QPushButton::clicked, this, &MainWindow::onOpen);
    connect(saveButton_, &QPushButton::clicked, this, &MainWindow::onSave);
    connect(resetButton, &QPushButton::clicked, this, &MainWindow::onReset);

    resize(1200, 650);
}

bool MainWindow::openFile(const QString& path) {
    QImageReader reader(path);
    reader.setAutoTransform(true);  // honor EXIF rotation
    QImage img = reader.read();
    if (img.isNull()) {
        QMessageBox::warning(this, tr("Open image"),
                             tr("Could not open %1:\n%2").arg(path, reader.errorString()));
        return false;
    }
    // RGBA8888 = bytes R, G, B, A in memory: exactly what the GPU image expects.
    // A 32-bit format never has row padding, so the rows are tightly packed.
    img = img.convertToFormat(QImage::Format_RGBA8888);

    try {
        gpu_->setImage(img.constBits(), img.width(), img.height());
    } catch (const std::exception& e) {
        QMessageBox::critical(this, tr("GPU error"), QString::fromUtf8(e.what()));
        return false;
    }
    original_ = img;
    result_ = QImage(img.size(), QImage::Format_RGBA8888);
    originalView_->setImage(original_);
    saveButton_->setEnabled(true);
    setWindowTitle(tr("GPU RGB Adder - %1").arg(QFileInfo(path).fileName()));
    process();
    return true;
}

void MainWindow::setOffsets(int r, int g, int b) {
    spinR_->setValue(r);
    spinG_->setValue(g);
    spinB_->setValue(b);
    debounce_->stop();
    process();
}

void MainWindow::process() {
    if (original_.isNull()) return;
    const int r = spinR_->value(), g = spinG_->value(), b = spinB_->value();

    double gpuMs = 0;
    QElapsedTimer total;
    total.start();
    try {
        gpuMs = gpu_->apply(r, g, b, result_.bits());
    } catch (const std::exception& e) {
        QMessageBox::critical(this, tr("GPU error"), QString::fromUtf8(e.what()));
        return;
    }
    const qint64 totalMs = total.elapsed();
    resultView_->setImage(result_);

    QString status = tr("%1 x %2 px   |   R %3%4  G %5%6  B %7%8   |   shader: %9   total incl. copies: %10 ms")
        .arg(original_.width()).arg(original_.height())
        .arg(r >= 0 ? "+" : "").arg(r)
        .arg(g >= 0 ? "+" : "").arg(g)
        .arg(b >= 0 ? "+" : "").arg(b)
        .arg(gpuMs >= 0 ? QString::number(gpuMs, 'f', 2) + " ms" : tr("n/a"))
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
    status += mismatches == 0 ? tr("   |   CPU check: OK")
                              : tr("   |   CPU check: %1 WRONG bytes").arg(mismatches);
#endif
    statusLabel_->setText(status);
}

void MainWindow::onOpen() {
    QStringList patterns;
    for (const QByteArray& fmt : QImageReader::supportedImageFormats())
        patterns << "*." + QString::fromLatin1(fmt);
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open image"), QString(),
        tr("Images (%1);;All files (*)").arg(patterns.join(' ')));
    if (!path.isEmpty()) openFile(path);
}

void MainWindow::onSave() {
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Save result"), "result.png",
        tr("PNG (*.png);;JPEG (*.jpg *.jpeg);;All files (*)"));
    if (path.isEmpty()) return;
    QImageWriter writer(path);
    if (!writer.write(result_))
        QMessageBox::warning(this, tr("Save result"),
                             tr("Could not save %1:\n%2").arg(path, writer.errorString()));
}

void MainWindow::onReset() { setOffsets(0, 0, 0); }

void MainWindow::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* e) {
    const QList<QUrl> urls = e->mimeData()->urls();
    if (!urls.isEmpty() && urls.first().isLocalFile()) openFile(urls.first().toLocalFile());
}
