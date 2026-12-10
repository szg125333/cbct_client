/**
 * @file scan_sequencer.h
 * @brief 扫描编排状态机（纯逻辑）
 *
 * 职责：吃「PLC 快照 + 外部事实 + 停止请求」，吐「命令字 + 动作 + 状态码」。
 * 不碰网络、UI、VTK、文件系统——因此可完全离线验证（P1 阶段的核心收益）。
 *
 * 唯一权威：全程序只有这里的 m_state 一个扫描状态值；
 * 它被镜像到 PlcCommandBlock::hostState 供 PLC 观察，但读回值不参与推进。
 */
#ifndef CBCT_SCAN_SEQUENCER_H
#define CBCT_SCAN_SEQUENCER_H

#include "device/plc/plc_blocks.h"
#include "device/scan/projection_angle_table.h"
#include "device/scan/scan_state.h"

#include <QMetaType>
#include <QString>

#include <cstdint>

namespace cbct {

/// 平板/算法等模块的参数下发进度（由上层提供；PLC 参数由状态机自己驱动）
enum class ParamStage {
    Idle,     ///< 尚未开始
    Applying, ///< 下发中
    Ok,       ///< 全部回读通过
    Failed,   ///< 任一模块失败/超时
};

/// 每拍喂给状态机的输入
struct ScanInputs {
    int64_t nowMs = 0;
    plc::PlcSnapshot snap;

    // —— 参数写入状态的外部事实（PLC 侧：写→回读，两拍）——
    bool paramWriteAck = false;       ///< 参数块写回执成功
    bool paramWriteFailed = false;    ///< 参数块写失败
    bool paramReadbackOk = false;     ///< 回读校验一致
    bool paramReadbackFailed = false; ///< 回读校验不一致
    bool moduleParamsOk = false;      ///< 平板/算法参数已就绪
    bool moduleParamsFailed = false;  ///< 平板/算法参数失败
    QString moduleFailedName;

    // —— 准备阶段（落盘预检等）——
    bool diskCheckDone = false;
    bool diskCheckOk = false;
    QString diskStatus;
    uint32_t dataFramesAvailable = 0;

    // —— 采集阶段的外部事实 ——
    uint32_t framesReceived = 0;   ///< 探测器已交出的帧数
    bool queuesDrained = false;    ///< 图像/算法/落盘队列均已排空
    bool analysisDone = false;     ///< finishScan 已返回（或模拟实现已结束）
    int64_t lastFrameAtMs = 0;     ///< 最后一帧到达时刻（看门狗用）

    // —— 请求 ——
    StopRequest pendingStop; ///< 本拍待处理停止请求（None 表示无）
    bool startRequested = false;
    bool resetRequested = false;
    bool homeRequested = false;
};

/// 状态机本拍输出的动作
struct ScanOutputs {
    uint16_t hostState = 0;   ///< 对外状态码（写 PlcCommandBlock::hostState）
    uint16_t commandBits = 0; ///< 写 PLC 的命令字
    bool needApplyParams = false;  ///< 本拍发起「写参数块」
    bool needVerifyParams = false; ///< 本拍发起「回读参数块校验」
    bool needDiskCheck = false;    ///< 触发落盘空间/带宽预检
    bool needStartDetector = false;
    bool needStopDetector = false;
    bool needStartWriter = false;
    bool needFinishWriter = false;
    bool needAbortAnalyzer = false;
    bool needWriteManifest = false;
    uint16_t newFault = 0;    ///< 本拍新产生的故障码（0 = 无）
    QString note;             ///< 迁移说明（日志/诊断用）
};

/// 编排参数（全部可在配方/配置里覆盖）
struct ScanConfig {
    double startAngleDeg = 0.0;
    double endAngleDeg = 360.0;
    double angleToleranceDeg = 0.5;
    bool requireStartAngle = true; ///< Preparing 是否要求「已在起始角」
    uint32_t expectedFrames = 720;
    int frameIntervalMs = 25;
    int homingTimeoutMs = 15000;
    int prepareTimeoutMs = 10000;
    int analyzeTimeoutMs = 2000;  ///< Quick 停止时等算法的最长时间
    int drainTimeoutMs = 5000;    ///< 排空总超时（到点强制收尾）
    int frameWatchdogFactor = 3;  ///< 帧看门狗：间隔 × 该系数
    int frameWatchdogMinMs = 500; ///< 帧看门狗下限（下游背压会让帧合法地迟到）
    double droppedRatioLimit = 0.05;
};

class ScanSequencer
{
public:
    explicit ScanSequencer(const ScanConfig &config = ScanConfig());

    ScanState state() const { return m_state; }
    uint16_t faultCode() const { return static_cast<uint16_t>(m_fault); }
    QString faultDetail() const { return m_faultDetail; }
    const ScanConfig &config() const { return m_cfg; }
    void setConfig(const ScanConfig &config) { m_cfg = config; }
    const ScanSummary &summary() const { return m_summary; }

    /// 角度表（用于进度、掉帧、manifest）；不持有所有权
    void setAngleTable(ProjectionAngleTable *table) { m_angles = table; }

    /// 采集进度（度，基于实测角度）
    double progressDeg() const;
    /// 缺失角度条数
    uint32_t droppedFrames() const;

    /// 推进一拍
    ScanOutputs step(const ScanInputs &in);

    /**
     * @brief 由链路层强制置故障（通信中断等：无法走正常停止流程时用）
     *
     * 采集中会顺带完成收尾（写 manifest），Idle 下则直接进 Fault。
     */
    void forceFault(ScanFaultCode code, const QString &detail, int64_t nowMs);

private:
    /// 单个状态的动作（step 内部可能连跑多趟，让「刚迁入的状态」当拍生效）
    void runState(const ScanInputs &in, ScanOutputs *out);
    void enter(ScanState next, int64_t nowMs, const QString &why);
    void raiseFault(ScanFaultCode code, const QString &detail, int64_t nowMs,
                    ScanOutputs *out);
    void enterStopping(StopKind kind, uint16_t code, int64_t nowMs, const char *source,
                       ScanOutputs *out);
    void finishScan(int64_t nowMs, const QString &note);
    bool plcReady(const plc::PlcStatusBlock &status) const;
    bool atStartAngle(const plc::PlcStatusBlock &status) const;
    bool reachedEndAngle(const plc::PlcStatusBlock &status) const;

    ScanConfig m_cfg;
    ScanState m_state = ScanState::Idle;
    ScanFaultCode m_fault = ScanFaultCode::None;
    QString m_faultDetail;
    int64_t m_stateEnteredMs = 0;
    int64_t m_scanStartedMs = 0;
    StopKind m_stopKind = StopKind::None;
    uint16_t m_stopCode = 0;
    const char *m_stopSource = "";
    ScanSummary m_summary;
    ProjectionAngleTable *m_angles = nullptr;
    bool m_manifestPending = false;
    bool m_kickedDiskCheck = false;
    bool m_paramWriteSent = false; ///< 参数块是否已发出（进入回读阶段）
    int m_paramRetry = 0;          ///< 参数写入重试次数
    double m_lastAngleDeg = 0.0;
    uint32_t m_lastFramesReceived = 0;
};

} // namespace cbct

// 跨线程下发扫描配置
Q_DECLARE_METATYPE(cbct::ScanConfig)

#endif // CBCT_SCAN_SEQUENCER_H
