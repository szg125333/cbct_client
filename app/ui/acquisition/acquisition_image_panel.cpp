#include "acquisition_image_panel.h"
#include "ui_acquisition_image_panel.h"

#include "bridge/detector_bridge.h"
#include "common/log_service.h"

#include <QPixmap>
#include <QPushButton>
#include <QTimer>

#include <algorithm>
#include <cstdint>

AcquisitionImagePanel::AcquisitionImagePanel(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::AcquisitionImagePanel)
{
    ui->setupUi(this);

    ui->imageLabel->setAlignment(Qt::AlignCenter);
    ui->imageLabel->setMinimumSize(320, 240);
    ui->imageLabel->setStyleSheet(QStringLiteral("background:#111; color:#888;"));

    ui->progressBar->setRange(0, 1000);
    ui->progressBar->setValue(0);

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(33); // UI 侧约 30fps 取帧
    connect(m_pollTimer, &QTimer::timeout, this, &AcquisitionImagePanel::onPollTimer);

    connect(ui->btnStop, &QPushButton::clicked, this, &AcquisitionImagePanel::stopRequested);
}

AcquisitionImagePanel::~AcquisitionImagePanel()
{
    stopPolling();
    delete ui;
}

void AcquisitionImagePanel::setDetectorBridge(DetectorBridge *bridge)
{
    m_bridge = bridge;
}

void AcquisitionImagePanel::setExpectedFrames(int total)
{
    m_expectedFrames = total;
}

void AcquisitionImagePanel::setScanProgress(double doneDeg, double spanDeg)
{
    m_progressDeg = doneDeg;
    if (spanDeg > 0.001) {
        m_spanDeg = spanDeg;
    }
    const int value = static_cast<int>(std::min(1.0, m_progressDeg / m_spanDeg) * 1000.0);
    ui->progressBar->setValue(qBound(0, value, 1000));
}

void AcquisitionImagePanel::startPolling()
{
    CBCT_LOG_DEBUG("ui", "2D 采集页开始拉帧");
    m_pollTimer->start();
}

void AcquisitionImagePanel::stopPolling()
{
    if (m_pollTimer->isActive()) {
        CBCT_LOG_DEBUG("ui", "2D 采集页停止拉帧");
    }
    m_pollTimer->stop();
}

void AcquisitionImagePanel::onPollTimer()
{
    if (!m_bridge) {
        return;
    }
    cbct::FrameRef frame;
    if (m_bridge->tryPopFrame(frame) && frame) {
        showFrame(frame);
    }
}

QImage AcquisitionImagePanel::toGrayscale8(const cbct::ProjectionFrame &frame)
{
    const int w = frame.width();
    const int h = frame.height();
    if (w <= 0 || h <= 0 || !frame.buffer) {
        return QImage();
    }

    const std::vector<uint16_t> &raw = frame.buffer->pixels;
    const std::size_t pixels = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (raw.size() < pixels) {
        return QImage();
    }

    // 本帧 min/max 线性拉伸到 0..255（逐帧自适应，和改造前的显示效果一致）
    uint16_t lo = 0xFFFF;
    uint16_t hi = 0;
    for (std::size_t i = 0; i < pixels; ++i) {
        const uint16_t v = raw[i];
        if (v < lo) {
            lo = v;
        }
        if (v > hi) {
            hi = v;
        }
    }
    const uint32_t span = (hi > lo) ? static_cast<uint32_t>(hi - lo) : 1u;

    QImage image(w, h, QImage::Format_Grayscale8);
    const int stride = image.bytesPerLine();
    for (int y = 0; y < h; ++y) {
        uchar *out = image.bits() + y * stride;
        const uint16_t *row = raw.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            out[x] = static_cast<uchar>(((static_cast<uint32_t>(row[x]) - lo) * 255u) / span);
        }
    }
    return image;
}

void AcquisitionImagePanel::showFrame(const cbct::FrameRef &frame)
{
    const QImage image = toGrayscale8(*frame);
    if (!image.isNull()) {
        const QPixmap pm = QPixmap::fromImage(image);
        const QSize target = ui->imageLabel->size();
        if (target.width() > 8 && target.height() > 8) {
            ui->imageLabel->setPixmap(pm.scaled(target, Qt::KeepAspectRatio, Qt::FastTransformation));
        } else {
            ui->imageLabel->setPixmap(pm);
        }
    }

    ++m_shown;
    const int total = (m_expectedFrames > 0) ? m_expectedFrames : 0;
    if (total > 0) {
        ui->lbFrame->setText(tr("帧 %1 / %2    角度 %3°%4")
                                 .arg(frame->seq + 1)
                                 .arg(total)
                                 .arg(frame->angleDeg, 0, 'f', 2)
                                 .arg(frame->angleFromPlc ? QString()
                                                          : QStringLiteral("（推算）")));
    } else {
        ui->lbFrame->setText(
            tr("帧 %1    角度 %2°").arg(frame->seq + 1).arg(frame->angleDeg, 0, 'f', 2));
    }
}

void AcquisitionImagePanel::onAcquisitionFinished()
{
    CBCT_LOG_INFO("ui", "采集完成，抽干显示队列（已显示 {} 帧）", m_shown);
    if (m_bridge) {
        cbct::FrameRef frame;
        while (m_bridge->tryPopFrame(frame) && frame) {
            showFrame(frame);
        }
    }
    ui->lbFrame->setText(tr("采集完成（共显示 %1 帧）").arg(m_shown));
    ui->progressBar->setValue(1000);
}

void AcquisitionImagePanel::onAcquisitionError(const QString &message)
{
    CBCT_LOG_ERROR("ui", "采集显示错误: {}", message.toStdString());
    ui->lbFrame->setText(tr("错误: %1").arg(message));
}

void AcquisitionImagePanel::resetDisplay()
{
    ui->imageLabel->clear();
    ui->imageLabel->setText(tr("等待采集…"));
    ui->lbFrame->setText(tr("帧 — / —"));
    ui->progressBar->setValue(0);
    m_shown = 0;
    m_progressDeg = 0.0;
}
