#include "device/detector_simulator.h"

#include "common/log_service.h"

#include <QDateTime>
#include <memory>

namespace cbct {

namespace {

int64_t nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

} // namespace

DetectorSimulator::DetectorSimulator(QObject *parent)
    : QObject(parent)
{
    // 定时器作为子对象，moveToThread 时一起进工作线程
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, &DetectorSimulator::onTick);
}

DetectorSimulator::~DetectorSimulator()
{
    if (m_timer) {
        m_timer->stop();
    }
}

void DetectorSimulator::setState(DetectorState state)
{
    if (m_state == state) {
        return;
    }
    m_state = state;
    emit stateChanged(static_cast<int>(state));
}

void DetectorSimulator::fail(const QString &message)
{
    m_lastError = message;
    CBCT_LOG_ERROR("device", message.toStdString());
    if (m_timer) {
        m_timer->stop();
    }
    setState(DetectorState::Error);
    emit errorOccurred(message);
}

bool DetectorSimulator::beginAcquisition(const cbct::DetectorParams &params,
                                         const QString &projectionDir,
                                         const cbct::DetectorRunParams &run)
{
    m_lastError.clear();

    if (m_state == DetectorState::Running) {
        m_lastError = QStringLiteral("采集进行中");
        return false;
    }
    if (params.frameRateFps <= 0) {
        m_lastError = QStringLiteral("平板帧率非法");
        return false;
    }
    if (!m_sink) {
        m_lastError = QStringLiteral("帧出口未配置");
        return false;
    }
    if (!m_pool) {
        m_lastError = QStringLiteral("缓冲池未配置");
        return false;
    }

    setState(DetectorState::ApplyingParams);
    m_params = params;
    m_run = run;

    setState(DetectorState::Initializing);
    QString localError;
    if (!m_sequence.open(projectionDir, &localError)) {
        fail(localError);
        return false;
    }

    // 池块尺寸必须与数据源一致，否则读帧会落在错误步长上
    if (m_pool->width() != m_sequence.width() || m_pool->height() != m_sequence.height()) {
        fail(QStringLiteral("缓冲池尺寸(%1x%2)与投影数据(%3x%4)不一致")
                 .arg(m_pool->width())
                 .arg(m_pool->height())
                 .arg(m_sequence.width())
                 .arg(m_sequence.height()));
        return false;
    }

    m_nextIndex = 0;
    m_produced = 0;
    m_elapsed.start();

    setState(DetectorState::Running);
    m_timer->start(qMax(1, m_run.intervalMs));

    CBCT_LOG_INFO("device", "平板开始出帧 dir={} frames={} interval={}ms",
                  projectionDir.toStdString(), m_sequence.frameCount(), m_run.intervalMs);
    return true;
}

void DetectorSimulator::endAcquisition()
{
    CBCT_LOG_INFO("device", "平板停止出帧 state={} produced={}", static_cast<int>(m_state),
                  m_produced);
    if (m_timer) {
        m_timer->stop();
    }
    if (m_state == DetectorState::Running || m_state == DetectorState::Initializing) {
        setState(DetectorState::Idle);
    }
}

void DetectorSimulator::onTick()
{
    if (m_state != DetectorState::Running) {
        m_timer->stop();
        return;
    }

    const int total = m_sequence.frameCount();
    const int maxFrames = (m_run.maxFrames > 0)
                              ? qMin(static_cast<int>(m_run.maxFrames), total)
                              : total;
    const qint64 interval = qMax(1, m_run.intervalMs);

    // 按经过时间计算「应出帧数」并追赶：QTimer 在背压/IO 卡顿后会丢 tick，
    // 只出 1 帧会永久落后，导致 20s 到终点时帧数不足（如 464/720）。
    qint64 due = m_elapsed.elapsed() / interval;
    if (due < 1) {
        due = 1; // 首拍至少出 1 帧
    }
    if (due > maxFrames) {
        due = maxFrames;
    }

    constexpr int kMaxCatchUpFramesPerTick = 4; // 避免单次 tick 长时间占住事件循环
    int producedThisTick = 0;
    while (m_produced < static_cast<quint32>(due) && producedThisTick < kMaxCatchUpFramesPerTick) {
        if (!produceFrame()) {
            if (m_state != DetectorState::Running) {
                return; // produceFrame 内 fail() 已停表并上报错误
            }
            m_timer->stop();
            CBCT_LOG_INFO("device", "平板全部帧发完 total={}", total);
            setState(DetectorState::Finished);
            emit finished();
            return;
        }
        ++producedThisTick;
    }

    if (m_state == DetectorState::Running && m_produced >= static_cast<quint32>(maxFrames)) {
        m_timer->stop();
        CBCT_LOG_INFO("device", "平板全部帧发完 total={}", total);
        setState(DetectorState::Finished);
        emit finished();
    }
}

bool DetectorSimulator::produceFrame()
{
    const int total = m_sequence.frameCount();
    if (m_nextIndex >= total) {
        return false;
    }
    if (m_run.maxFrames > 0 && m_produced >= m_run.maxFrames) {
        return false; // 本次计划帧数已达成
    }

    // 取池块：池空则等待（全局背压点），超时视为下游异常
    auto block = m_pool->acquire(m_run.poolTimeoutMs);
    if (!block) {
        fail(QStringLiteral("帧缓冲池耗尽（下游处理不过来）"));
        return false;
    }

    const uint32_t seq = static_cast<uint32_t>(m_nextIndex);
    QString error;
    if (!m_sequence.readFrame(m_nextIndex, block->pixels.data(), block->pixels.size(), &error)) {
        fail(error);
        return false;
    }

    int32_t angleMilliDeg = 0;
    bool fromPlc = false;
    if (m_angleLookup) {
        fromPlc = m_angleLookup(seq, &angleMilliDeg);
    }
    const double angleDeg =
        fromPlc ? static_cast<double>(angleMilliDeg) / 1000.0
                : m_run.fallbackStartAngleDeg + static_cast<double>(seq) * m_run.fallbackStepDeg;
    if (!fromPlc && seq < 3) {
        CBCT_LOG_DEBUG("device", "帧 {} 角度取配方推算值 {:.3f}", seq, angleDeg);
    }

    auto frame = std::make_shared<ProjectionFrame>();
    frame->seq = seq;
    frame->timestampMs = nowMs();
    frame->angleDeg = angleDeg;
    frame->angleFromPlc = fromPlc;
    frame->buffer = block; // shared_ptr<FrameBuffer> → shared_ptr<const FrameBuffer>

    ++m_nextIndex;
    ++m_produced;

    // Block 策略：队列满则阻塞在此，形成采集侧背压
    m_sink->push(FrameRef(frame));
    emit frameProduced(seq);
    return true;
}

} // namespace cbct
