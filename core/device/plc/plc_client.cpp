#include "device/plc/plc_client.h"

#include "common/app_paths.h"
#include "common/log_service.h"
#include "device/plc/modbus_tcp_transport.h"

#include <QDateTime>
#include <QMutexLocker>
#include <QTimer>

#include <algorithm>

namespace cbct {

namespace {

int64_t nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

StopKind kindFromInt(int kind)
{
    switch (kind) {
    case 1:
        return StopKind::Orderly;
    case 2:
        return StopKind::Quick;
    case 3:
        return StopKind::Abort;
    default:
        return StopKind::None;
    }
}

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

} // namespace

PlcClient::PlcClient(QObject *parent)
    : QObject(parent)
{
    m_transport = new ModbusTcpTransport(this);
    m_ownsTransport = true;
    connect(m_transport, &IPlcTransport::connected, this, &PlcClient::onTransportConnected);
    connect(m_transport, &IPlcTransport::disconnected, this, &PlcClient::onTransportDisconnected);
    m_sequencer.setAngleTable(&m_angles);
}

PlcClient::~PlcClient()
{
    if (m_timer) {
        m_timer->stop();
    }
}

void PlcClient::setTransport(IPlcTransport *transport)
{
    if (!transport || transport == m_transport) {
        return;
    }
    disconnect(m_transport, nullptr, this, nullptr);
    if (m_ownsTransport) {
        m_transport->deleteLater();
    }
    m_transport = transport;
    m_ownsTransport = false;
    connect(m_transport, &IPlcTransport::connected, this, &PlcClient::onTransportConnected);
    connect(m_transport, &IPlcTransport::disconnected, this, &PlcClient::onTransportDisconnected);
}

void PlcClient::setSequencerConfig(const ScanConfig &config)
{
    m_sequencer.setConfig(config);
    m_tickMs = 50;
}

// ---------------------------------------------------------------- 生命周期

void PlcClient::start()
{
    if (m_started) {
        return;
    }
    m_started = true;

    if (!m_timer) {
        m_timer = new QTimer(this);
        m_timer->setTimerType(Qt::PreciseTimer);
        connect(m_timer, &QTimer::timeout, this, &PlcClient::onPlcWork);
    }
    m_timer->start(static_cast<int>(m_tickMs));
    m_reconnectAtMs = nowMs();

    CBCT_LOG_INFO("device", "PLC 客户端启动 tick={}ms target={}:{}", m_tickMs,
                  paths::plcHost().toStdString(), paths::plcPort());
}

void PlcClient::shutdown()
{
    m_shuttingDown = true;
    if (m_timer) {
        m_timer->stop();
    }
    if (m_transport) {
        m_transport->disconnectFromHost();
    }
    m_started = false;
    CBCT_LOG_INFO("device", "PLC 客户端已停止");
}

// ---------------------------------------------------------------- 访问器

plc::PlcSnapshot PlcClient::snapshot() const
{
    QMutexLocker locker(&m_mutex);
    return m_sharedSnapshot;
}

ScanState PlcClient::scanState() const
{
    QMutexLocker locker(&m_mutex);
    return m_sharedState;
}

uint16_t PlcClient::faultCode() const
{
    QMutexLocker locker(&m_mutex);
    return m_sharedFault;
}

ScanSummary PlcClient::summary() const
{
    QMutexLocker locker(&m_mutex);
    return m_sharedSummary;
}

double PlcClient::progressDeg() const
{
    QMutexLocker locker(&m_mutex);
    return m_sharedProgressDeg;
}

uint32_t PlcClient::droppedFrames() const
{
    QMutexLocker locker(&m_mutex);
    return m_angles.droppedCount();
}

ScanConfig PlcClient::scanConfig() const
{
    QMutexLocker locker(&m_mutex);
    return m_sharedConfig;
}

bool PlcClient::angleForFrame(uint32_t triggerIndex, int32_t *angleMilliDeg) const
{
    QMutexLocker locker(&m_mutex);
    return m_angles.angleMilliDeg(triggerIndex, angleMilliDeg);
}

// ---------------------------------------------------------------- 请求入口

void PlcClient::armStart()
{
    m_startArmed = true;
    m_armStartMs = nowMs();
    m_resetRequested = false;
    CBCT_LOG_INFO("device", "请求开始扫描");
}

void PlcClient::requestStop(int kind, uint16_t code, const QString &source)
{
    const StopKind stopKind = kindFromInt(kind);
    if (stopKind == StopKind::None) {
        return;
    }
    StopRequest req;
    req.kind = stopKind;
    req.code = code;
    req.atMs = nowMs();
    // source 用静态字符串，避免悬垂
    if (source == QLatin1String("operator")) {
        req.source = "operator";
    } else if (source == QLatin1String("detector")) {
        req.source = "detector";
    } else if (source == QLatin1String("writer")) {
        req.source = "writer";
    } else if (source == QLatin1String("plc")) {
        req.source = "plc";
    } else if (source == QLatin1String("watchdog")) {
        req.source = "watchdog";
    } else {
        req.source = "host";
    }
    m_stopRequests.push_back(req);
    if (m_stopRequests.size() > 16) {
        m_stopRequests.pop_front();
    }
}

void PlcClient::requestReset()
{
    m_resetRequested = true;
    m_startArmed = false;
}

void PlcClient::requestHome()
{
    m_homeRequested = true;
}

void PlcClient::configureScan(const cbct::ScanConfig &config)
{
    m_sequencer.setConfig(config);
    {
        QMutexLocker locker(&m_mutex);
        m_sharedConfig = config;
    }
    m_tickMs = 50;
    CBCT_LOG_INFO("device", "扫描配置 start={:.2f} end={:.2f} frames={} interval={}ms",
                  config.startAngleDeg, config.endAngleDeg, config.expectedFrames,
                  config.frameIntervalMs);
}

void PlcClient::applyParams(const cbct::plc::PlcParamBlock &params)
{
    m_pendingParams = params;
    m_pendingParams.crc16 = plc::computeParamCrc(params);
}

void PlcClient::reportModuleParams(int stage, const QString &failedModule)
{
    switch (stage) {
    case static_cast<int>(ParamStage::Ok):
        m_moduleParamStage = ParamStage::Ok;
        m_moduleFailedName.clear();
        break;
    case static_cast<int>(ParamStage::Failed):
        m_moduleParamStage = ParamStage::Failed;
        m_moduleFailedName = failedModule;
        break;
    case static_cast<int>(ParamStage::Applying):
        m_moduleParamStage = ParamStage::Applying;
        break;
    default:
        m_moduleParamStage = ParamStage::Idle;
        break;
    }
}

void PlcClient::setDiskCheck(bool done, bool ok, const QString &status)
{
    m_diskCheckDone = done;
    m_diskCheckOk = ok;
    m_diskStatus = status;
}

void PlcClient::setFramesReceived(quint32 frames)
{
    m_framesReceived = frames;
}

void PlcClient::setQueuesDrained(bool drained)
{
    m_queuesDrained = drained;
}

void PlcClient::setAnalysisDone(bool done)
{
    m_analysisDone = done;
}

void PlcClient::notifyFrame()
{
    m_lastFrameAtMs = nowMs();
}

// ---------------------------------------------------------------- 链路

void PlcClient::onTransportConnected()
{
    m_commFailCount = 0;
    m_lastGoodRxMs = nowMs();
    m_linkFaultLatched = false; // 重新连上：恢复告警能力
    m_heartbeatStall = 0;
    m_reconnectBackoffMs = 1000;
    m_reconnectAtMs = 0;
    CBCT_LOG_INFO("device", "PLC 连接就绪");
}

void PlcClient::onTransportDisconnected(const QString &reason)
{
    handleLinkFailure(reason, nowMs());
}

void PlcClient::tryReconnect(int64_t now)
{
    if (now < m_reconnectAtMs) {
        return;
    }
    m_transport->connectToHost(paths::plcHost(), paths::plcPort());
    m_reconnectBackoffMs = std::min(m_reconnectBackoffMs * 2, 10000);
    m_reconnectAtMs = now + m_reconnectBackoffMs;
}

void PlcClient::handleLinkFailure(const QString &reason, int64_t now)
{
    if (m_shuttingDown || m_linkFaultLatched) {
        return; // 主动退出，或本次断链已经报过（避免每拍重复报同一个故障）
    }
    m_linkFaultLatched = true;
    CBCT_LOG_ERROR("device", "PLC 链路故障：{}", reason.toStdString());

    m_sequencer.forceFault(ScanFaultCode::CommTimeout, reason, now);
    publishStateChange();
    emit faultRaised(static_cast<int>(ScanFaultCode::CommTimeout), reason);

    m_commFailCount = 0;
    m_reconnectBackoffMs = 1000;
    m_reconnectAtMs = now + m_reconnectBackoffMs;
    if (m_transport->isConnected()) {
        m_transport->disconnectFromHost();
    }
}

// ---------------------------------------------------------------- 参数下发

// ---------------------------------------------------------------- 一拍

void PlcClient::consumeStatus(const plc::PlcStatusBlock &status, int64_t now)
{
    m_lastValidSnapMs = now;
    {
        QMutexLocker locker(&m_mutex);
        m_sharedSnapshot.valid = true;
        m_sharedSnapshot.capturedAtMs = now;
        m_sharedSnapshot.status = status;
        m_angles.consume(status.trace, plc::kTraceDepth, status.traceHead, status.traceTotal);
        m_snapshot = m_sharedSnapshot;
    }

    // 心跳停滞：PLC 扫描计数不再前进
    if (status.heartbeatIn == m_lastHeartbeatIn) {
        ++m_heartbeatStall;
        if (m_heartbeatStall >= 3) {
            m_heartbeatStall = 0;
            handleLinkFailure(QStringLiteral("PLC 心跳停滞"), now);
            return;
        }
    } else {
        m_heartbeatStall = 0;
        m_lastHeartbeatIn = status.heartbeatIn;
    }

    // 设备故障边沿：0 → 非 0 才触发一次，避免每拍重复
    if (status.faultCode != 0 && m_prevPlcFault == 0) {
        StopRequest req;
        req.kind = StopKind::Abort;
        req.code = static_cast<uint16_t>(ScanFaultCode::PlcFaultBase) + status.faultCode;
        req.source = "plc";
        req.atMs = now;
        m_stopRequests.push_back(req);
    }
    m_prevPlcFault = status.faultCode;
}

ScanInputs PlcClient::buildInputs(int64_t now)
{
    ScanInputs in;
    in.nowMs = now;
    in.snap = m_snapshot;

    in.paramWriteAck = m_paramWriteAck;
    in.paramWriteFailed = m_paramWriteFailed;
    in.paramReadbackOk = m_paramReadbackOk;
    in.paramReadbackFailed = m_paramReadbackFailed;
    in.moduleParamsOk = (m_moduleParamStage == ParamStage::Ok);
    in.moduleParamsFailed = (m_moduleParamStage == ParamStage::Failed);
    in.moduleFailedName = m_moduleFailedName;
    in.diskCheckDone = m_diskCheckDone;
    in.diskCheckOk = m_diskCheckOk;
    in.diskStatus = m_diskStatus;

    in.framesReceived = m_framesReceived;
    // 有探针（ClientCore 总会注入分发器探针）时以探针为准；否则用外部注入的
    // 标志。之前的 `probe() && m_queuesDrained` 因后者从不置 true，导致
    // Stopping 永远等满 drainTimeoutMs。
    in.queuesDrained = m_drainProbe ? m_drainProbe() : m_queuesDrained;
    in.analysisDone = m_analysisDone;
    in.lastFrameAtMs = m_lastFrameAtMs;

    // 停止请求：取最高等级，其余丢弃（升级语义由状态机保证）
    StopRequest best;
    best.kind = StopKind::None;
    while (!m_stopRequests.empty()) {
        const StopRequest &front = m_stopRequests.front();
        if (kindRank(front.kind) >= kindRank(best.kind)) {
            best = front;
        }
        m_stopRequests.pop_front();
    }
    in.pendingStop = best;

    in.startRequested = m_startArmed;
    in.resetRequested = m_resetRequested;
    in.homeRequested = m_homeRequested;
    m_resetRequested = false;
    m_homeRequested = false;
    return in;
}

void PlcClient::handleOutputs(const ScanOutputs &out, int64_t now)
{
    Q_UNUSED(now);
    if (out.needApplyParams) {
        emit applyParamsRequested();
    }
    if (out.needDiskCheck) {
        emit diskCheckRequested();
    }
    if (out.needStartDetector) {
        m_framesReceived = 0;
        m_lastFrameAtMs = 0;
        m_queuesDrained = false;
        m_analysisDone = false;
        emit detectorStartRequested();
    }
    if (out.needStopDetector) {
        emit detectorStopRequested();
    }
    if (out.needStartWriter) {
        emit writerStartRequested();
    }
    if (out.needFinishWriter) {
        emit writerFinishRequested();
    }
    if (out.needAbortAnalyzer) {
        emit analyzerAbortRequested();
    }
    if (out.needWriteManifest) {
        emit manifestRequested();
    }
}

void PlcClient::publishStateChange()
{
    const ScanState state = m_sequencer.state();
    bool changed = false;
    {
        QMutexLocker locker(&m_mutex);
        changed = (m_sharedState != state);
        m_sharedState = state;
        m_sharedFault = m_sequencer.faultCode();
        m_sharedSummary = m_sequencer.summary();
        m_sharedProgressDeg = m_sequencer.progressDeg();
    }
    if (changed) {
        emit scanStateChanged(static_cast<int>(state));
    }
}

void PlcClient::onPlcWork()
{
    const int64_t now = nowMs();

    // 1) 连接管理
    if (!m_transport->isConnected()) {
        tryReconnect(now);
    }

    // 2) 事务超时：只负责解开卡住的事务；链路是否故障由「多久没收到任何成功包」判定
    if (m_transport->busy() && (now - m_transport->pendingSinceMs() > m_transactionTimeoutMs)) {
        CBCT_LOG_WARN("device", "PLC 事务超时 {}ms，放弃在飞事务",
                      static_cast<int>(now - m_transport->pendingSinceMs()));
        m_transport->abortPending();
        ++m_commFailCount;
    }
    if (m_transport->isConnected() && m_lastGoodRxMs > 0
        && (now - m_lastGoodRxMs > m_linkStaleMs)) {
        handleLinkFailure(QStringLiteral("通信超时（%1 ms 无响应）").arg(now - m_lastGoodRxMs), now);
    }
    // 已经在跑扫描（或刚点了开始）却一直拿不到反馈块 → 直接判未连接，别让状态机空等
    const bool wantPlc = m_startArmed || (m_sequencer.state() != ScanState::Idle
                                          && m_sequencer.state() != ScanState::Finished);
    if (wantPlc && m_lastValidSnapMs > 0 && (now - m_lastValidSnapMs > m_noLinkFaultMs)) {
        handleLinkFailure(QStringLiteral("PLC 无响应（%1 ms 无有效反馈块）").arg(now - m_lastValidSnapMs),
                          now);
    }
    if (wantPlc && m_lastValidSnapMs == 0 && m_startArmed && (now - m_armStartMs > m_noLinkFaultMs)) {
        handleLinkFailure(QStringLiteral("PLC 未连接（%1:%2）")
                              .arg(paths::plcHost())
                              .arg(paths::plcPort()),
                          now);
    }

    // 3) 读结果
    QVector<quint16> registers;
    if (m_transport->takeReadResult(&registers)) {
        m_commFailCount = 0;
        m_lastGoodRxMs = now;
        if (m_readKind == ReadKind::Status) {
            plc::PlcStatusBlock status;
            if (plc::statusFromRegisters(registers, &status)) {
                consumeStatus(status, now);
            }
        } else {
            plc::PlcParamBlock readback;
            const bool ok = plc::paramFromRegisters(registers, &readback)
                            && readback.crc16 == plc::computeParamCrc(readback)
                            && readback.targetAngleMilliDeg == m_pendingParams.targetAngleMilliDeg
                            && readback.speedMilliDegS == m_pendingParams.speedMilliDegS;
            m_paramReadbackOk = ok;
            m_paramReadbackFailed = !ok;
            if (!ok) {
                CBCT_LOG_WARN("device", "PLC 参数回读不一致");
            }
        }
    }

    // 4) 写结果
    bool writeOk = false;
    if (m_transport->takeWriteResult(&writeOk)) {
        m_lastGoodRxMs = now;
        if (m_writeIsParam) {
            m_writeIsParam = false;
            m_paramWriteAck = writeOk;
            m_paramWriteFailed = !writeOk;
        }
    }

    // 6) 推进状态机（用本拍已取到的快照）
    const ScanState before = m_sequencer.state();
    const ScanInputs in = buildInputs(now);
    const ScanOutputs out = m_sequencer.step(in);

    // 一次性回执消费掉（避免下一拍重复看到）
    m_paramWriteAck = false;
    m_paramWriteFailed = false;
    m_paramReadbackOk = false;
    m_paramReadbackFailed = false;

    if (m_sequencer.state() != before) {
        CBCT_LOG_INFO("device", "扫描状态 {} → {}（{}）", scanStateName(before),
                      scanStateName(m_sequencer.state()), out.note.toStdString());
    }
    if (m_sequencer.state() == ScanState::Acquiring) {
        m_startArmed = false;
    }
    if (out.newFault != 0) {
        emit faultRaised(static_cast<int>(out.newFault), scanFaultText(out.newFault));
    }
    handleOutputs(out, now);

    // 7) 事务调度：由状态机输出来驱动（参数块写/回读 → 命令块 → 状态读）
    if (m_transport->isConnected()) {
        if (out.needApplyParams && !out.needVerifyParams) {
            if (m_transport->beginWriteRegisters(plc::kParamAddr,
                                                 plc::paramToRegisters(m_pendingParams))) {
                m_writeIsParam = true;
            }
        } else if (out.needVerifyParams) {
            if (m_transport->beginReadHolding(plc::kParamAddr, plc::kParamRegs)) {
                m_readKind = ReadKind::Param;
            }
        }

        // 命令块每拍写：hostState 镜像 + commandBits + 心跳
        plc::PlcCommandBlock cmd;
        cmd.hostState = out.hostState;
        cmd.commandBits = out.commandBits;
        cmd.heartbeatOut = ++m_heartbeatOut;
        if (m_transport->beginWriteRegisters(plc::kCmdAddr, plc::commandToRegisters(cmd))) {
            m_writeIsParam = false; // 该写的响应是命令块
        }

        // 状态块读（参数回读那一拍让位给参数）
        if (!out.needVerifyParams) {
            if (m_transport->beginReadInputs(plc::kStatusAddr, plc::kStatusRegs)) {
                m_readKind = ReadKind::Status;
            }
        }
    }

    // 9) 发布共享镜像（状态变化时发信号）
    publishStateChange();
}

} // namespace cbct
