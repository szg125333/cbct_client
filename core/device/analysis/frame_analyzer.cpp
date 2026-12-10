#include "device/analysis/frame_analyzer.h"

#include "common/log_service.h"

#include <QDateTime>
#include <QMutexLocker>

namespace cbct {

AnalyzerRunner::AnalyzerRunner(BoundedChannel<FrameRef> *channel, FrameAnalyzer *analyzer,
                               QObject *parent)
    : QThread(parent)
    , m_channel(channel)
    , m_analyzer(analyzer)
{
}

AnalyzerRunner::~AnalyzerRunner()
{
    requestInterruption();
    if (m_channel) {
        m_channel->abort();
    }
    wait(1500);
}

void AnalyzerRunner::beginScan(const ScanContext &context)
{
    if (m_analyzer) {
        m_analyzer->clearResult();
    }
    QMutexLocker locker(&m_stateMutex);
    m_pendingContext = context;
    m_beginPending = true;
    m_active = true;
    m_finishRequested = false;
    CBCT_LOG_DEBUG("device", "分析器准备接收扫描 {}（计划 {} 帧）", context.scanId,
                   context.expectedFrames);
}

void AnalyzerRunner::requestFinish()
{
    QMutexLocker locker(&m_stateMutex);
    m_finishRequested = true;
}

void AnalyzerRunner::applyPendingBegin()
{
    bool beginPending = false;
    ScanContext context;
    {
        QMutexLocker locker(&m_stateMutex);
        beginPending = m_beginPending;
        context = m_pendingContext;
        m_beginPending = false;
    }
    if (beginPending && m_analyzer) {
        m_analyzer->beginScan(context);
    }
}

bool AnalyzerRunner::isActive() const
{
    QMutexLocker locker(&m_stateMutex);
    return m_active;
}

void AnalyzerRunner::run()
{
    CBCT_LOG_INFO("device", "分析线程启动");

    while (!isInterruptionRequested()) {
        applyPendingBegin();

        FrameRef frame;
        const bool got = m_channel ? m_channel->pop(frame, 50) : false;
        if (got && frame) {
            // 帧可能在 beginScan 之前就到了：先补处理，避免丢掉起始帧
            applyPendingBegin();
            {
                QMutexLocker locker(&m_stateMutex);
                m_lastFeedMs = QDateTime::currentMSecsSinceEpoch();
            }
            if (isActive() && m_analyzer) {
                m_analyzer->feedFrame(frame);
            }
        }

        bool finish = false;
        {
            QMutexLocker locker(&m_stateMutex);
            finish = m_finishRequested;
        }
        // 收尾宽限：通道空了还要再等 200 ms，避免分发器那一帧还在飞就提前结束
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        bool gracePassed = false;
        {
            QMutexLocker locker(&m_stateMutex);
            gracePassed = (nowMs - m_lastFeedMs) >= 200;
        }
        if (finish && (!m_channel || m_channel->size() == 0) && gracePassed) {
            QMutexLocker locker(&m_stateMutex);
            m_finishRequested = false;
            m_active = false;
            locker.unlock();
            if (m_analyzer) {
                const ResultRef result = m_analyzer->finishScan();
                m_analyzer->storeResult(result);
                emit scanFinished(result);
            }
        }
    }

    CBCT_LOG_INFO("device", "分析线程退出");
}

} // namespace cbct
