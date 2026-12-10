/**
 * @file detector_bridge.h
 * @brief app ↔ core 平板适配层：启动/停止出帧，并从显示通道取帧
 *
 * 使用约定：本对象属于 UI 线程。
 */
#ifndef DETECTOR_BRIDGE_H
#define DETECTOR_BRIDGE_H

#include "device/image/projection_frame.h"
#include "recipe/recipe_params.h"

#include <QObject>
#include <QString>

/**
 * @class DetectorBridge
 * @brief 出帧启停 + 显示取帧；节拍由 PLC 实测角速度推导（拿不到则用配方帧率）
 */
class DetectorBridge : public QObject
{
    Q_OBJECT

public:
    explicit DetectorBridge(QObject *parent = nullptr);

    /// 配置 + 打开序列 + 开始出帧（同步等待工作线程返回）
    bool startWithRecipe(const cbct::Recipe &recipe, QString *error = nullptr);

    /// 异步停止出帧
    void stop();

    /// UI 线程：从显示通道非阻塞取一帧（DropOldest 策略，永不阻塞采集）
    bool tryPopFrame(cbct::FrameRef &out);

    /// 显示通道积压帧数（调试）
    int pendingFrames() const;

    /// 本次已产出帧数
    quint32 producedFrames() const;

signals:
    void started();
    void stopped();
    void productionFinished(int totalFrames);
    void acquisitionError(const QString &message);

private:
    quint32 m_produced = 0;
};

#endif // DETECTOR_BRIDGE_H
