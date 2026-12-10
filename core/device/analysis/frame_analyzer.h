/**
 * @file frame_analyzer.h
 * @brief 在线逐帧分析接口（快且可丢）+ 驱动它的线程
 *
 * 与离线重建的区别（刻意分开）：
 * - 本接口在**采集过程中**跑，毫秒级，卡住会反压采集
 * - Reconstructor 在采集**结束之后**跑，秒~分钟级，不影响采集
 *
 * 本阶段只提供模拟实现（打日志），真正的算法以后替换。
 */
#ifndef CBCT_FRAME_ANALYZER_H
#define CBCT_FRAME_ANALYZER_H

#include "device/image/bounded_channel.h"
#include "device/image/projection_frame.h"

#include <QMetaType>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QThread>

#include <memory>

namespace cbct {

/// 一次扫描的上下文（beginScan 时下发）
struct ScanContext {
    uint32_t scanId = 0;
    uint32_t expectedFrames = 0;
    double startAngleDeg = 0.0;
    double endAngleDeg = 0.0;
    QString recipeName;
};

/// 在线分析结果
struct AnalyzeResult {
    bool ok = false;
    uint32_t frames = 0;
    uint32_t badFrames = 0;
    double minPixel = 0.0;
    double maxPixel = 0.0;
    double meanPixel = 0.0;
    QString note;
};

using ResultRef = std::shared_ptr<const AnalyzeResult>;

/// 逐帧分析接口
class FrameAnalyzer : public QObject
{
    Q_OBJECT

public:
    explicit FrameAnalyzer(QObject *parent = nullptr)
        : QObject(parent)
    {
    }
    ~FrameAnalyzer() override = default;

    virtual void beginScan(const ScanContext &context) = 0;
    virtual void feedFrame(const FrameRef &frame) = 0;
    virtual ResultRef finishScan() = 0;

    /// 非阻塞查最近一次结果（UI 用；不要用它等结果）
    ResultRef lastResult() const
    {
        QMutexLocker locker(&m_mutex);
        return m_lastResult;
    }

    /// 新一轮开始前清空（避免 manifest 拿到上一轮结果）
    void clearResult()
    {
        QMutexLocker locker(&m_mutex);
        m_lastResult.reset();
    }

    void storeResult(const ResultRef &result)
    {
        {
            QMutexLocker locker(&m_mutex);
            m_lastResult = result;
        }
        emit analysisReady(result);
    }

signals:
    /// 结果就绪（跨线程自动 Queued）
    void analysisReady(cbct::ResultRef result);

private:
    mutable QMutex m_mutex;
    ResultRef m_lastResult;
};

/**
 * @class AnalyzerRunner
 * @brief 把「分析通道」与「FrameAnalyzer」连起来的工作线程
 *
 * 唯一消费者：从通道 pop 到帧就喂给 analyzer；停止时 finishScan 并回报状态机。
 */
class AnalyzerRunner : public QThread
{
    Q_OBJECT

public:
    AnalyzerRunner(BoundedChannel<FrameRef> *channel, FrameAnalyzer *analyzer,
                   QObject *parent = nullptr);
    ~AnalyzerRunner() override;

    void beginScan(const ScanContext &context);
    void requestFinish();

signals:
    void scanFinished(cbct::ResultRef result);

protected:
    void run() override;

private:
    /// 处理挂起的 beginScan（循环顶部与取到帧后各调一次，避免起始帧被丢）
    void applyPendingBegin();
    bool isActive() const;

    BoundedChannel<FrameRef> *m_channel = nullptr;
    FrameAnalyzer *m_analyzer = nullptr;

    mutable QMutex m_stateMutex;
    ScanContext m_pendingContext;
    bool m_beginPending = false;
    bool m_active = false;
    bool m_finishRequested = false;
    qint64 m_lastFeedMs = 0; ///< 最后一帧到达时刻（收尾宽限用）
};

} // namespace cbct

Q_DECLARE_METATYPE(cbct::ScanContext)
Q_DECLARE_METATYPE(cbct::ResultRef)

#endif // CBCT_FRAME_ANALYZER_H
