#ifndef ACQUISITION_IMAGE_PANEL_H
#define ACQUISITION_IMAGE_PANEL_H

#include "device/image/projection_frame.h"

#include <QImage>
#include <QWidget>

class DetectorBridge;
class QTimer;

namespace Ui {
class AcquisitionImagePanel;
}

/**
 * @class AcquisitionImagePanel
 * @brief 右侧 stack 页：2D 投影预览
 *
 * 消费模型：定时从显示通道 tryPop（DropOldest，不反压采集）。
 * 像素是原始 uint16，**8bit 拉伸在这里做**（core 不再提前转 QImage）。
 */
class AcquisitionImagePanel : public QWidget
{
    Q_OBJECT

public:
    explicit AcquisitionImagePanel(QWidget *parent = nullptr);
    ~AcquisitionImagePanel() override;

    void setDetectorBridge(DetectorBridge *bridge); ///< 由 MainWindow 注入

    /// 本次计划帧数（用于进度显示）
    void setExpectedFrames(int total);
    /// 扫描进度（度），由状态机实测角度驱动
    void setScanProgress(double doneDeg, double spanDeg);

public slots:
    void startPolling();
    void stopPolling();
    void onAcquisitionFinished();
    void onAcquisitionError(const QString &message);
    void resetDisplay();

signals:
    void stopRequested();

private slots:
    void onPollTimer();

private:
    void showFrame(const cbct::FrameRef &frame);
    static QImage toGrayscale8(const cbct::ProjectionFrame &frame);

    Ui::AcquisitionImagePanel *ui;
    DetectorBridge *m_bridge = nullptr;
    QTimer *m_pollTimer = nullptr;
    int m_expectedFrames = 0;
    double m_progressDeg = 0.0;
    double m_spanDeg = 360.0;
    int m_shown = 0;
};

#endif // ACQUISITION_IMAGE_PANEL_H
