/**
 * @file plc_client.h
 * @brief plc-worker 执行体：50 ms 一拍，读反馈块 → 推进状态机 → 写命令块
 *
 * 线程约定：
 * - 本对象 moveToThread 到 plc-worker 线程，QTimer 与所有槽都在该线程执行
 * - 任意线程可调 snapshot()/scanState()/angleForFrame()（内部加锁拷贝）
 * - 任意线程通过 requestXxx() 投递请求（QueuedConnection），状态机只有这一个写者
 *
 * 纪律：
 * - 不在本线程做阻塞 IO：所有事务异步，超时按 tick 判定
 * - 读回的状态不参与推进（只用于判断通信健康）
 */
#ifndef CBCT_PLC_CLIENT_H
#define CBCT_PLC_CLIENT_H

#include "device/plc/iplc_transport.h"
#include "device/plc/plc_blocks.h"
#include "device/scan/projection_angle_table.h"
#include "device/scan/scan_sequencer.h"
#include "device/scan/scan_state.h"

#include <QMutex>
#include <QObject>
#include <QString>

#include <deque>
#include <functional>

class QTimer;

namespace cbct {

class PlcClient : public QObject
{
    Q_OBJECT

public:
    explicit PlcClient(QObject *parent = nullptr);
    ~PlcClient() override;

    /// 注入传输实现（默认自建 ModbusTcpTransport；测试可注入假实现）
    void setTransport(IPlcTransport *transport);

    /// 注入「下游队列是否排空」探针（Stopping 的判据之一）
    void setDrainProbe(std::function<bool()> probe) { m_drainProbe = std::move(probe); }
    void setSequencerConfig(const ScanConfig &config);

    // ---------------- 任意线程可调（加锁拷贝） ----------------
    plc::PlcSnapshot snapshot() const;
    ScanState scanState() const;
    uint16_t faultCode() const;
    ScanSummary summary() const;
    double progressDeg() const;
    uint32_t droppedFrames() const;
    ScanConfig scanConfig() const;

    /// 按帧序号取实测角度（milli-degree）；未知返回 false
    bool angleForFrame(uint32_t triggerIndex, int32_t *angleMilliDeg) const;

public slots:
    /// 在 plc-worker 线程启动定时器并开始连接
    void start();
    void shutdown();

    // ---- 扫描控制 ----
    void armStart(); ///< 请求开始（自动走 Preparing → Ready → Acquiring）
    void requestStop(int kind, uint16_t code, const QString &source);
    void requestReset();
    void requestHome();

    // ---- 外部事实注入 ----
    void configureScan(const cbct::ScanConfig &config);       ///< 下发扫描配置（角度/帧数）
    void applyParams(const cbct::plc::PlcParamBlock &params);  ///< 下发 PLC 参数块
    void reportModuleParams(int stage, const QString &failedModule); ///< 平板/算法参数结果
    void setDiskCheck(bool done, bool ok, const QString &status);
    void setFramesReceived(quint32 frames);
    void setQueuesDrained(bool drained);
    void setAnalysisDone(bool done);
    void notifyFrame(); ///< 收到一帧（帧看门狗计时）

signals:
    void scanStateChanged(int state);                ///< ScanState
    void faultRaised(int code, const QString &text);

    // ---- 状态机请求上层执行的动作 ----
    void applyParamsRequested();      ///< Preparing：请下发参数（含平板/算法）
    void diskCheckRequested();        ///< Preparing：请做落盘空间/带宽预检
    void detectorStartRequested();    ///< Acquiring：开始出帧
    void detectorStopRequested();     ///< Stopping/Fault：停止出帧
    void writerStartRequested();      ///< Acquiring：开始落盘
    void writerFinishRequested();     ///< Stopping：flush + close
    void analyzerAbortRequested();    ///< Abort：放弃排空
    void manifestRequested();         ///< 收尾：写 manifest（取 summary()）

private slots:
    void onPlcWork();
    void onTransportConnected();
    void onTransportDisconnected(const QString &reason);

private:
    enum class ReadKind {
        Status,
        Param,
    };

    ScanInputs buildInputs(int64_t nowMs);
    void consumeStatus(const plc::PlcStatusBlock &status, int64_t nowMs);
    void handleOutputs(const ScanOutputs &out, int64_t nowMs);
    void handleLinkFailure(const QString &reason, int64_t nowMs);
    void tryReconnect(int64_t nowMs);
    void publishStateChange();
    ParamStage combinedParamStage() const;
    void setStateMirror(ScanState state);

    IPlcTransport *m_transport = nullptr;
    bool m_ownsTransport = false;
    QTimer *m_timer = nullptr;

    ScanSequencer m_sequencer;
    std::function<bool()> m_drainProbe;
    ProjectionAngleTable m_angles; ///< 由 m_mutex 保护（外部按序号查）

    // ---- 链路健康 ----
    int64_t m_tickMs = 50;
    // 50ms 轮询下 40ms 余量过小：落盘/高负载时线程被调度延迟就会误判超时并
    // 断开重连。真正链路故障由 m_lastGoodRxMs（500ms 无成功收包）兜底。
    int m_transactionTimeoutMs = 150;
    int m_commFailCount = 0;
    int64_t m_lastGoodRxMs = 0;   ///< 最近一次成功收包时刻（链路健康判据）
    int64_t m_lastValidSnapMs = 0;///< 最近一次拿到有效反馈块的时刻
    int m_noLinkFaultMs = 1500;   ///< 扫描期间超过该时长无有效快照 → 判未连接
    int m_linkStaleMs = 500;      ///< 超过该时长无任何成功收包 → 判链路故障
    int m_heartbeatStall = 0;
    uint16_t m_lastHeartbeatIn = 0;
    uint16_t m_heartbeatOut = 0;
    uint16_t m_prevPlcFault = 0;
    int64_t m_reconnectAtMs = 0;
    int m_reconnectBackoffMs = 1000;
    bool m_started = false;
    bool m_shuttingDown = false;
    bool m_linkFaultLatched = false; ///< 链路故障只报一次，连上再解锁

    // ---- 外部事实（只在 plc-worker 线程读写）----
    ParamStage m_moduleParamStage = ParamStage::Idle;
    QString m_moduleFailedName;
    bool m_diskCheckDone = false;
    bool m_diskCheckOk = false;
    QString m_diskStatus;
    uint32_t m_framesReceived = 0;
    bool m_queuesDrained = false;
    bool m_analysisDone = false;
    int64_t m_lastFrameAtMs = 0;
    bool m_startArmed = false;
    int64_t m_armStartMs = 0;
    bool m_resetRequested = false;
    bool m_homeRequested = false;
    std::deque<StopRequest> m_stopRequests;

    // ---- 参数块的 IO 回执（一次性事件，喂给状态机后清空）----
    plc::PlcParamBlock m_pendingParams;
    bool m_paramWriteAck = false;
    bool m_paramWriteFailed = false;
    bool m_paramReadbackOk = false;
    bool m_paramReadbackFailed = false;

    // ---- 本线程持有的最新反馈块 ----
    plc::PlcSnapshot m_snapshot;
    ReadKind m_readKind = ReadKind::Status;
    bool m_writeIsParam = false;

    // ---- 对外共享（m_mutex 保护）----
    mutable QMutex m_mutex;
    plc::PlcSnapshot m_sharedSnapshot;
    ScanState m_sharedState = ScanState::Idle;
    uint16_t m_sharedFault = 0;
    ScanSummary m_sharedSummary;
    ScanConfig m_sharedConfig;
    double m_sharedProgressDeg = 0.0;
};

} // namespace cbct

#endif // CBCT_PLC_CLIENT_H
