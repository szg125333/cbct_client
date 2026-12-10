/**
 * @file projection_writer.h
 * @brief 实时落盘：逐帧写 .his + 收尾写 AcquisitionManifest.json
 *
 * 关键纪律：
 * - **绝不丢帧**：队列策略是 Block，写失败上报（不静默降级为仅内存）
 * - **缓冲写 + 定时 fsync**（默认每 256 帧 + 收尾），禁止每帧 fsync
 * - 采集线程不碰 QFile：写盘只在本线程
 * - 中途失败/急停也要留下可追溯的目录与 manifest（标状态，不删）
 */
#ifndef CBCT_PROJECTION_WRITER_H
#define CBCT_PROJECTION_WRITER_H

#include "device/analysis/frame_analyzer.h"
#include "device/image/bounded_channel.h"
#include "device/image/projection_frame.h"
#include "device/scan/scan_state.h"

#include <QMutex>
#include <QObject>
#include <QString>
#include <QThread>
#include <QVector>

#include <atomic>
#include <functional>

namespace cbct {

/// 预检结果
struct WritePreflightResult {
    bool ok = false;
    qint64 requiredBytes = 0;
    double requiredMbps = 0.0; ///< 需求写带宽（MB/s）
    double measuredMbps = 0.0; ///< 实测写带宽（MB/s）
    QString message;
};

/// 一次扫描的落盘上下文
struct WriteRequest {
    QString recipeJson; ///< 配方完整快照（不是只存 id）
    uint32_t expectedFrames = 0;
    double startAngleDeg = 0.0;
    double endAngleDeg = 0.0;
    int frameIntervalMs = 25;
    int width = 0;
    int height = 0;
    QString note;
};

class ProjectionWriter : public QThread
{
    Q_OBJECT

public:
    explicit ProjectionWriter(QObject *parent = nullptr);
    ~ProjectionWriter() override;

    void setChannel(BoundedChannel<FrameRef> *channel) { m_channel = channel; }

    /// 角度来源（manifest 用权威角度表，而不是帧上的兜底值）
    using AngleProvider = std::function<bool(uint32_t, int32_t *)>;
    void setAngleProvider(AngleProvider provider) { m_angleProvider = std::move(provider); }

    /**
     * @brief 落盘前预检：空间 + 写带宽基准测试
     * @param rootDir 采集根目录
     * @param request 本次扫描参数（用于估算体积与需求带宽）
     */
    static WritePreflightResult preflight(const QString &rootDir, const WriteRequest &request);

    /// 开始一次落盘（在工作线程执行）：建目录、记 manifest 种子
    bool beginScan(const QString &rootDir, const WriteRequest &request, QString *error);

    /// 分析结果来源（收尾时拉取一次，供 manifest 记录）
    using AnalysisProvider = std::function<ResultRef()>;
    void setAnalysisProvider(AnalysisProvider provider) { m_analysisProvider = std::move(provider); }

    /// 请求收尾（排空后写 manifest）
    void requestFinish(const ScanSummary &summary, const ResultRef &analysis);

    /// 立即放弃（急停）：不再写剩余帧，但仍写最小 manifest
    void requestAbort(const ScanSummary &summary);

    QString outputDir() const;
    quint32 writtenFrames() const { return m_written.load(); }

signals:
    void scanFinished(bool ok, const QString &message);

protected:
    void run() override;

private:
    bool writeOneFrame(const FrameRef &frame, QString *error);
    bool writeManifest(const QString &status, const QString &note, QString *error);
    void applyFinishRequest();

    BoundedChannel<FrameRef> *m_channel = nullptr;
    AngleProvider m_angleProvider;
    AnalysisProvider m_analysisProvider;

    mutable QMutex m_stateMutex;
    QString m_rootDir;
    QString m_outputDir;
    WriteRequest m_request;
    bool m_beginPending = false;
    bool m_active = false;
    bool m_finishRequested = false;
    bool m_abortRequested = false;
    ScanSummary m_summary;
    ResultRef m_analysis;
    QVector<qint64> m_frameTimestamps;
    QVector<int32_t> m_frameAnglesMilliDeg;

    std::atomic<quint32> m_written{0};
};

} // namespace cbct

#endif // CBCT_PROJECTION_WRITER_H
