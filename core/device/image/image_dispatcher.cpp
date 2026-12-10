#include "device/image/image_dispatcher.h"

#include "common/log_service.h"

#include <QMutexLocker>

namespace cbct {

ImageDispatcher::ImageDispatcher(int displayCapacity, int analysisCapacity, int writerCapacity,
                                 QObject *parent)
    : QThread(parent)
    , m_input(8, BoundedChannel<FrameRef>::Policy::Block)
    , m_display(displayCapacity, BoundedChannel<FrameRef>::Policy::DropOldest)
    , m_analysis(analysisCapacity, BoundedChannel<FrameRef>::Policy::Block)
    , m_writer(writerCapacity, BoundedChannel<FrameRef>::Policy::Block)
{
}

ImageDispatcher::~ImageDispatcher()
{
    stopDispatch();
}

void ImageDispatcher::startDispatch()
{
    if (isRunning()) {
        return;
    }
    m_input.reopen();
    m_display.reopen();
    m_analysis.reopen();
    m_writer.reopen();
    start();
}

void ImageDispatcher::stopDispatch()
{
    m_input.abort();
    m_display.abort();
    m_analysis.abort();
    m_writer.abort();
    requestInterruption();
    if (isRunning()) {
        wait(1500);
    }
}

void ImageDispatcher::resetForScan()
{
    m_input.clear();
    m_display.clear();
    m_analysis.clear();
    m_writer.clear();
    QMutexLocker locker(&m_statsMutex);
    m_stats = Stats();
}

bool ImageDispatcher::queuesDrained() const
{
    if (m_input.size() != 0) {
        return false;
    }
    // 显示队列是 DropOldest、只服务当前画面，不构成采集背压；UI 不在拉帧时
    // 它可能一直非空，不应该把 Stopping 拖到 drainTimeout。
    if (m_analysisEnabled.load() && m_analysis.size() != 0) {
        return false;
    }
    if (m_writerEnabled.load() && m_writer.size() != 0) {
        return false;
    }
    return true;
}

ImageDispatcher::Stats ImageDispatcher::stats() const
{
    QMutexLocker locker(&m_statsMutex);
    return m_stats;
}

void ImageDispatcher::run()
{
    CBCT_LOG_INFO("device", "图像分发线程启动");

    while (!isInterruptionRequested()) {
        FrameRef frame;
        if (!m_input.pop(frame, 100)) {
            continue;
        }
        if (!frame) {
            continue;
        }

        {
            QMutexLocker locker(&m_statsMutex);
            ++m_stats.received;
        }

        // 显示：DropOldest，push 永不阻塞
        const quint64 before = m_display.droppedCount();
        m_display.push(frame, 0);
        if (m_display.droppedCount() != before) {
            QMutexLocker locker(&m_statsMutex);
            m_stats.displayDropped = m_display.droppedCount();
        }
        {
            QMutexLocker locker(&m_statsMutex);
            ++m_stats.displayPushed;
        }

        // 算法 / 落盘：Block，满了等待消费者（真背压）
        if (m_analysisEnabled.load()) {
            if (m_analysis.push(frame)) {
                QMutexLocker locker(&m_statsMutex);
                ++m_stats.analysisPushed;
            }
        }
        if (m_writerEnabled.load()) {
            if (m_writer.push(frame)) {
                QMutexLocker locker(&m_statsMutex);
                ++m_stats.writerPushed;
            }
        }
    }

    CBCT_LOG_INFO("device", "图像分发线程退出");
}

} // namespace cbct
