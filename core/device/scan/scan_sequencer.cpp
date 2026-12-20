#include "device/scan/scan_sequencer.h"

#include <algorithm>
#include <cmath>

namespace cbct {

namespace {

/// 停止等级：越大越紧急（只允许升级）
int kindRank(StopKind kind)
{
    switch (kind) {
    case StopKind::None:
        return 0;
    case StopKind::Orderly:
        return 1;
    case StopKind::Quick:
        return 2;
    case StopKind::Abort:
        return 3;
    }
    return 0;
}

/// 归一化到 [0, 360)
double normalizeDeg(double deg)
{
    double d = std::fmod(deg, 360.0);
    if (d < 0.0) {
        d += 360.0;
    }
    return d;
}

} // namespace

ScanSequencer::ScanSequencer(const ScanConfig &config)
    : m_cfg(config)
{
}

void ScanSequencer::enter(ScanState next, int64_t nowMs, const QString &why)
{
    Q_UNUSED(why);
    if (m_state == next) {
        return;
    }
    m_state = next;
    m_stateEnteredMs = nowMs;
    if (next == ScanState::ParamWriting) {
        m_kickedDiskCheck = false;
        m_paramWriteSent = false;
        m_paramRetry = 0;
    }
}

void ScanSequencer::raiseFault(ScanFaultCode code, const QString &detail, int64_t nowMs,
                               ScanOutputs *out)
{
    if (out) {
        out->newFault = static_cast<uint16_t>(code);
        out->commandBits = 0; // 立即禁曝光
        out->needStopDetector = true;
    }
    // 只锁存首因：后续连锁故障不覆盖
    if (m_fault == ScanFaultCode::None) {
        m_fault = code;
        m_faultDetail = detail;
    }
    enter(ScanState::Fault, nowMs, detail);
}

void ScanSequencer::enterStopping(StopKind kind, uint16_t code, int64_t nowMs,
                                  const char *source, ScanOutputs *out)
{
    m_stopKind = kind;
    m_stopCode = code;
    m_stopSource = source ? source : "";

    if (kind != StopKind::Orderly) {
        const ScanFaultCode faultCode = static_cast<ScanFaultCode>(code);
        if (m_fault == ScanFaultCode::None && faultCode != ScanFaultCode::None) {
            m_fault = faultCode;
            m_faultDetail = scanFaultText(code);
        }
        if (out) {
            out->newFault = static_cast<uint16_t>(m_fault);
        }
    }

    if (out) {
        out->needStopDetector = true;
        out->needFinishWriter = true; // 停止后 writer 必须 flush + close
        if (kind == StopKind::Abort) {
            out->needAbortAnalyzer = true; // 急停放弃排空
        }
    }
    enter(ScanState::Stopping, nowMs, QStringLiteral("进入停止流程"));
}

void ScanSequencer::finishScan(int64_t nowMs, const QString &note)
{
    m_summary.valid = true;
    m_summary.finishedAtMs = nowMs;
    m_summary.stopKind = m_stopKind;
    m_summary.faultCode = static_cast<uint16_t>(m_fault);
    m_summary.framesExpected = m_cfg.expectedFrames;
    m_summary.framesReceived = m_lastFramesReceived;
    if (m_angles) {
        m_summary.droppedFrames = m_angles->droppedCount();
        m_summary.firstAngleDeg = m_angles->firstAngleDeg();
        m_summary.lastAngleDeg = m_angles->lastAngleDeg();
    }
    m_summary.note = note;
    m_manifestPending = true;

    if (m_fault != ScanFaultCode::None) {
        enter(ScanState::Fault, nowMs, note);
    } else {
        enter(ScanState::Finished, nowMs, note);
    }
}

bool ScanSequencer::plcReady(const plc::PlcStatusBlock &status) const
{
    if (status.state & plc::PlcFault) {
        return false;
    }
    if (status.faultCode != 0) {
        return false;
    }
    if (!(status.state & plc::PlcServoEnabled)) {
        return false;
    }
    if (!(status.state & plc::PlcInterlockOk)) {
        return false;
    }
    if (m_cfg.requireStartAngle && !atStartAngle(status)) {
        return false;
    }
    return true;
}

bool ScanSequencer::atStartAngle(const plc::PlcStatusBlock &status) const
{
    const double nowDeg = static_cast<double>(status.angleMilliDeg) / 1000.0;
    const double diff = std::fabs(normalizeDeg(nowDeg - m_cfg.startAngleDeg));
    const double signedDiff = (diff > 180.0) ? (360.0 - diff) : diff;
    return signedDiff <= m_cfg.angleToleranceDeg;
}

bool ScanSequencer::reachedEndAngle(const plc::PlcStatusBlock &status) const
{
    Q_UNUSED(status);
    double span = normalizeDeg(m_cfg.endAngleDeg - m_cfg.startAngleDeg);
    if (span < 0.001) {
        span = 360.0; // 起止同角视为整圈
    }
    const double covered = normalizeDeg(m_lastAngleDeg - m_cfg.startAngleDeg);
    return covered + m_cfg.angleToleranceDeg >= span;
}

double ScanSequencer::progressDeg() const
{
    double span = normalizeDeg(m_cfg.endAngleDeg - m_cfg.startAngleDeg);
    if (span < 0.001) {
        span = 360.0;
    }
    const double covered = normalizeDeg(m_lastAngleDeg - m_cfg.startAngleDeg);
    return std::min(covered, span);
}

uint32_t ScanSequencer::droppedFrames() const
{
    return m_angles ? m_angles->droppedCount() : 0;
}

void ScanSequencer::forceFault(ScanFaultCode code, const QString &detail, int64_t nowMs)
{
    if (m_fault == ScanFaultCode::None) {
        m_fault = code;
        m_faultDetail = detail;
    }
    if (m_state == ScanState::Fault) {
        return;
    }
    switch (m_state) {
    case ScanState::Acquiring:
    case ScanState::Stopping:
    case ScanState::Ready:
        finishScan(nowMs, detail); // finishScan 因 m_fault != None 会落到 Fault
        break;
    default:
        enter(ScanState::Fault, nowMs, detail);
        break;
    }
}

ScanOutputs ScanSequencer::step(const ScanInputs &in)
{
    ScanOutputs out;
    const plc::PlcStatusBlock &st = in.snap.status;

    m_lastFramesReceived = in.framesReceived;
    if (in.snap.valid) {
        m_lastAngleDeg = static_cast<double>(st.angleMilliDeg) / 1000.0;
    }

    // Finished 收尾后自动回 Idle
    if (m_state == ScanState::Finished) {
        enter(ScanState::Idle, in.nowMs, QStringLiteral("收尾完成，回到空闲"));
    }

    // ---- 停止请求（可升级不可降级；只有本函数是状态写者）----
    if (in.pendingStop.kind != StopKind::None) {
        const StopKind reqKind = in.pendingStop.kind;
        switch (m_state) {
        case ScanState::Idle:
        case ScanState::Finished:
            out.note = QStringLiteral("空闲状态收到停止请求，忽略");
            break;
        case ScanState::Fault:
            break; // 已经停下来了
        case ScanState::Stopping:
            if (kindRank(reqKind) > kindRank(m_stopKind)) {
                m_stopKind = reqKind;
                m_stopCode = in.pendingStop.code;
                m_stopSource = in.pendingStop.source;
                out.note = QStringLiteral("停止升级");
                if (reqKind != StopKind::Orderly) {
                    // 升级本身即代表故障 → 锁存首因
                    const ScanFaultCode faultCode = static_cast<ScanFaultCode>(in.pendingStop.code);
                    if (m_fault == ScanFaultCode::None && faultCode != ScanFaultCode::None) {
                        m_fault = faultCode;
                        m_faultDetail = scanFaultText(in.pendingStop.code);
                        out.newFault = in.pendingStop.code;
                    }
                }
                if (reqKind == StopKind::Abort) {
                    out.needAbortAnalyzer = true;
                }
            }
            break;
        default:
            enterStopping(reqKind, in.pendingStop.code, in.nowMs, in.pendingStop.source, &out);
            break;
        }
    }

    // ---- 状态动作：连跑到状态稳定（≤3 趟），让刚迁入的状态当拍就发出动作 ----
    for (int pass = 0; pass < 3; ++pass) {
        const ScanState before = m_state;
        runState(in, &out);
        if (m_state == before) {
            break;
        }
    }

    // ---- manifest 一次性触发（本拍收官则本拍就写）----
    if (m_manifestPending) {
        out.needWriteManifest = true;
        m_manifestPending = false;
    }

    out.hostState = static_cast<uint16_t>(toHostStateCode(m_state));
    return out;
}

void ScanSequencer::runState(const ScanInputs &in, ScanOutputs *outp)
{
    ScanOutputs &out = *outp;
    const plc::PlcStatusBlock &st = in.snap.status;
    const bool linkOk = in.snap.valid;

    switch (m_state) {
    case ScanState::Idle:
        out.commandBits = 0; // 禁曝光
        if (in.resetRequested) {
            m_fault = ScanFaultCode::None;
            m_faultDetail.clear();
            m_stopKind = StopKind::None;
            m_stopCode = 0;
            m_summary = ScanSummary();
            out.note = QStringLiteral("复位");
        } else if (in.homeRequested) {
            enter(ScanState::Homing, in.nowMs, QStringLiteral("收到回零请求"));
        } else if (in.startRequested) {
            m_fault = ScanFaultCode::None;
            m_faultDetail.clear();
            m_stopKind = StopKind::None;
            m_stopCode = 0;
            m_summary = ScanSummary();
            enter(ScanState::ParamWriting, in.nowMs, QStringLiteral("收到开始请求"));
        }
        break;

    case ScanState::Homing:
        out.commandBits = plc::CmdHome;
        if (linkOk && (st.state & plc::PlcHomingDone)) {
            enter(ScanState::ParamWriting, in.nowMs, QStringLiteral("回零完成"));
        } else if (in.nowMs - m_stateEnteredMs > m_cfg.homingTimeoutMs) {
            raiseFault(ScanFaultCode::HomingTimeout, QStringLiteral("回零超时"), in.nowMs, &out);
        }
        break;

    case ScanState::ParamWriting: {
        // 状态码在这里就是「我正在写参数」：本拍要么发起写，要么发起回读校验
        out.commandBits = 0; // 参数写入期间禁止曝光

        // 先吃回执，再决定本拍发什么（避免回执那一拍重复写一次参数块）
        if (in.paramWriteAck) {
            m_paramWriteSent = true;
        }
        if (!m_paramWriteSent) {
            out.needApplyParams = true;  // 发起 FC16 写参数块
        } else {
            out.needVerifyParams = true; // 已回执：发起 FC03 回读校验
        }

        // 失败：重试 2 次，仍失败则锁存首因
        if (in.paramWriteFailed || in.paramReadbackFailed) {
            if (m_paramRetry < 2) {
                ++m_paramRetry;
                m_paramWriteSent = false;
                out.note = QStringLiteral("参数写入失败，重试 %1/2").arg(m_paramRetry);
            } else {
                raiseFault(ScanFaultCode::ParamApplyFailed,
                           QStringLiteral("参数写入失败（已重试 2 次）"), in.nowMs, &out);
            }
            break;
        }

        // 落盘预检（与参数写入并行做）
        if (!m_kickedDiskCheck) {
            out.needDiskCheck = true;
            m_kickedDiskCheck = true;
        }
        if (in.diskCheckDone && !in.diskCheckOk) {
            raiseFault(ScanFaultCode::DiskUnavailable, in.diskStatus, in.nowMs, &out);
            break;
        }

        if (in.moduleParamsFailed) {
            raiseFault(ScanFaultCode::ParamApplyFailed,
                       QStringLiteral("参数下发失败：%1").arg(in.moduleFailedName), in.nowMs, &out);
            break;
        }

        if (in.nowMs - m_stateEnteredMs > m_cfg.prepareTimeoutMs) {
            raiseFault(ScanFaultCode::PrepareTimeout, QStringLiteral("参数写入超时"), in.nowMs,
                       &out);
            break;
        }

        // 写已回执 + 回读一致 + 其他模块参数就绪 → 状态码改成「准备好了」
        if (m_paramWriteSent && in.paramReadbackOk && in.moduleParamsOk) {
            enter(ScanState::Ready, in.nowMs, QStringLiteral("参数写入完成，进入就绪"));
        }
        break;
    }

    case ScanState::Ready: {
        // 就绪：等设备（伺服/联锁/起始角），就绪后使能曝光等 start
        out.commandBits = 0;
        if (linkOk && !atStartAngle(st)) {
            out.commandBits = plc::CmdHome; // 不在起始角 → 请求归位
        } else if (plcReady(st)) {
            out.commandBits = plc::CmdExposureEnable;
        }

        if (linkOk && (st.state & plc::PlcEstopPressed)) {
            raiseFault(ScanFaultCode::EmergencyStop, QStringLiteral("急停按下"), in.nowMs, &out);
            break;
        }
        if (linkOk && !(st.state & plc::PlcInterlockOk)) {
            raiseFault(ScanFaultCode::InterlockOpen, QStringLiteral("联锁断开"), in.nowMs, &out);
            break;
        }
        if (in.nowMs - m_stateEnteredMs > m_cfg.prepareTimeoutMs) {
            const bool ready = plcReady(st);
            raiseFault(ScanFaultCode::PrepareTimeout,
                       ready ? QStringLiteral("就绪等待超时")
                             : QStringLiteral("设备未就绪（伺服/联锁/起始角）"),
                       in.nowMs, &out);
            break;
        }

        // 进入 Ready 的这一拍不立刻开采集：让状态码先以「就绪」对外可见一拍
        const bool stayedOneTick = (in.nowMs > m_stateEnteredMs);
        if (plcReady(st) && in.startRequested && stayedOneTick) {
            m_scanStartedMs = in.nowMs;
            m_summary = ScanSummary();
            m_summary.valid = true;
            m_summary.startedAtMs = in.nowMs;
            // 丢弃上一轮/进入前拍到的角度，避免第二圈一进来就判定「已到终点」
            m_lastAngleDeg = m_cfg.startAngleDeg;
            if (m_angles) {
                m_angles->reset(m_cfg.expectedFrames);
                m_angles->setBaseline(linkOk ? st.traceTotal : 0);
            }
            enter(ScanState::Acquiring, in.nowMs, QStringLiteral("开始采集"));
            out.needStartDetector = true;
            out.needStartWriter = true;
        }
        break;
    }

    case ScanState::Acquiring: {
        out.commandBits = plc::CmdExposureEnable | plc::CmdStart;

        // 0 帧看门狗：平板启动失败/数据源为空时 lastFrameAtMs 一直是 0，
        // 下面那条「帧迟到」看门狗不会触发，会一直空转到终点。
        // 给平板启动留足窗口：打开序列/首帧读取以及 UI 线程偶尔的排队
        // 都可能超过 500ms，0 帧看门狗用更宽的下限。
        const int64_t noFrameLimit =
            std::max<int64_t>(static_cast<int64_t>(m_cfg.frameIntervalMs)
                                  * m_cfg.frameWatchdogFactor,
                              std::max<int64_t>(m_cfg.frameWatchdogMinMs, 2000));
        if (in.framesReceived == 0 && in.lastFrameAtMs == 0
            && in.nowMs - m_stateEnteredMs > noFrameLimit) {
            enterStopping(StopKind::Quick, static_cast<uint16_t>(ScanFaultCode::DetectorError),
                          in.nowMs, "detector", &out);
            break;
        }

        // 帧看门狗：只盯「应该来但没来」的帧；平板已交完计划帧数就不算故障
        const bool moreFramesExpected =
            (m_cfg.expectedFrames == 0) || (in.framesReceived < m_cfg.expectedFrames);
        if (moreFramesExpected && in.lastFrameAtMs > 0) {
            // 背压（缓冲池/落盘慢）会让帧合法迟到，所以取 max(间隔×系数, 下限)
            const int64_t limit =
                std::max<int64_t>(static_cast<int64_t>(m_cfg.frameIntervalMs)
                                      * m_cfg.frameWatchdogFactor,
                                  m_cfg.frameWatchdogMinMs);
            if (in.nowMs - in.lastFrameAtMs > limit) {
                enterStopping(StopKind::Quick, static_cast<uint16_t>(ScanFaultCode::FrameWatchdog),
                              in.nowMs, "watchdog", &out);
                break;
            }
        }

        // 掉帧超限
        if (m_angles && m_angles->droppedRatio() > m_cfg.droppedRatioLimit) {
            enterStopping(StopKind::Quick, static_cast<uint16_t>(ScanFaultCode::DroppedFrames),
                          in.nowMs, "angle_table", &out);
            break;
        }

        // 到达终止角 → 有序停止。
        // 只认进入 Acquiring 之后捕获的快照，否则第二圈可能拿着上一圈的
        // 终点角度立即停止。
        // 必须等计划帧数全部收到再停：角度先到但平板/落盘还在追赶时，
        // 提前停机只会保存一部分帧却标记成功。
        if (in.snap.valid && in.snap.capturedAtMs > m_stateEnteredMs && reachedEndAngle(st)) {
            const bool allFrames =
                (m_cfg.expectedFrames == 0) || (in.framesReceived >= m_cfg.expectedFrames);
            if (allFrames) {
                enterStopping(StopKind::Orderly, 0, in.nowMs, "reached_end", &out);
                break;
            }
            // 帧未齐：继续 Acquiring 让模拟平板补帧；若帧完全停摆，
            // 由上方帧看门狗兜底进入故障停止。
        }
        break;
    }

    case ScanState::Stopping: {
        switch (m_stopKind) {
        case StopKind::Abort:
            out.commandBits = plc::CmdAbort;
            break;
        case StopKind::Quick:
            out.commandBits = plc::CmdQuickStop;
            break;
        default:
            out.commandBits = plc::CmdStop;
            break;
        }

        const int64_t elapsed = in.nowMs - m_stateEnteredMs;

        // 急停：断使能后不再等排空
        if (m_stopKind == StopKind::Abort) {
            finishScan(in.nowMs, QStringLiteral("急停：放弃排空"));
            break;
        }

        const bool stopped = linkOk && (st.velocityMilliDegS == 0);
        const bool analysisOk = in.analysisDone || (elapsed > m_cfg.analyzeTimeoutMs);
        if ((stopped && in.queuesDrained && analysisOk) || elapsed > m_cfg.drainTimeoutMs) {
            const QString note = (elapsed > m_cfg.drainTimeoutMs)
                                     ? QStringLiteral("排空超时强制收尾")
                                     : QStringLiteral("排空完成");
            finishScan(in.nowMs, note);
        }
        break;
    }

    case ScanState::Finished:
        out.commandBits = 0;
        break;

    case ScanState::Fault:
        // 急停类故障保持断使能，其余仅禁曝光
        out.commandBits = (m_stopKind == StopKind::Abort) ? plc::CmdAbort : 0;
        if (in.resetRequested) {
            m_fault = ScanFaultCode::None;
            m_faultDetail.clear();
            m_stopKind = StopKind::None;
            m_stopCode = 0;
            m_stopSource = "";
            m_summary = ScanSummary();
            enter(ScanState::Idle, in.nowMs, QStringLiteral("故障复位"));
        }
        break;
    }
}

} // namespace cbct
