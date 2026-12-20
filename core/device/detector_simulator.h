/**
 * @file detector_simulator.h
 * @brief 模拟平板：按节拍从 .his 序列取一帧，装进池块后推给分发线程
 *
 * 职责边界（P3 之后）：
 * - **只产原始 uint16 像素**，不做 8bit 拉伸（显示端自己转）
 * - 帧从 BufferPool 取块，用完由 shared_ptr 归还（零拷贝）
 * - 帧自带序号/时间戳/实测角度；角度优先问 PLC，拿不到用配方推算兜底
 * - 不管开始/停止的时机：由扫描状态机通过 DetectorBridge 下达
 */
#ifndef CBCT_DETECTOR_SIMULATOR_H
#define CBCT_DETECTOR_SIMULATOR_H

#include "device/detector_types.h"
#include "device/his_projection_sequence.h"
#include "device/image/bounded_channel.h"
#include "device/image/buffer_pool.h"
#include "device/image/projection_frame.h"
#include "recipe/recipe_params.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

#include <cstdint>
#include <functional>

namespace cbct {

class DetectorSimulator : public QObject
{
    Q_OBJECT

public:
    explicit DetectorSimulator(QObject *parent = nullptr);
    ~DetectorSimulator() override;

    /// 帧出口（分发线程的输入通道）
    void setFrameSink(BoundedChannel<FrameRef> *sink) { m_sink = sink; }
    /// 像素来源
    void setBufferPool(BufferPool *pool) { m_pool = pool; }

    /// 按帧序号查实测角度（milli-degree）；返回 false 表示暂无
    using AngleLookup = std::function<bool(uint32_t, int32_t *)>;
    void setAngleLookup(AngleLookup lookup) { m_angleLookup = std::move(lookup); }

    DetectorState state() const { return m_state; }
    int frameCount() const { return m_sequence.frameCount(); }
    quint32 produced() const { return m_produced; }
    QString lastError() const { return m_lastError; }

public slots:
    /// 在工作线程执行：校验参数 → 打开序列 → 启动出帧定时器
    bool beginAcquisition(const cbct::DetectorParams &params, const QString &projectionDir,
                          const cbct::DetectorRunParams &run);

    /// 停止出帧（abort 由上层负责；这里只停表并置 Idle）
    void endAcquisition();

signals:
    void frameProduced(quint32 seq);
    void finished();
    void errorOccurred(const QString &message);
    void stateChanged(int state);

private slots:
    void onTick();

private:
    void setState(DetectorState state);
    void fail(const QString &message);
    bool produceFrame();

    BoundedChannel<FrameRef> *m_sink = nullptr;
    BufferPool *m_pool = nullptr;
    AngleLookup m_angleLookup;

    DetectorState m_state = DetectorState::Idle;
    DetectorParams m_params;
    DetectorRunParams m_run;
    HisProjectionSequence m_sequence;
    QTimer *m_timer = nullptr;
    QElapsedTimer m_elapsed; ///< 用于按时间追赶应出帧数，避免 QTimer 丢 tick 后掉帧
    int m_nextIndex = 0;
    quint32 m_produced = 0;
    QString m_lastError;
};

} // namespace cbct

#endif // CBCT_DETECTOR_SIMULATOR_H
