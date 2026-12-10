/**
 * @file image_dispatcher.h
 * @brief 图像分发线程：把平板回调交出的帧扇出到显示 / 算法 / 落盘三条流
 *
 * 三路策略刻意不同：
 * - 显示  DropOldest（只关心当前画面，绝不反压采集）
 * - 算法  Block     （缺一帧结果就不对）
 * - 落盘  Block     （缺一帧数据就作废）
 *
 * 本线程只搬运引用（FrameRef），不碰像素。
 */
#ifndef CBCT_IMAGE_DISPATCHER_H
#define CBCT_IMAGE_DISPATCHER_H

#include "device/image/bounded_channel.h"
#include "device/image/projection_frame.h"

#include <QThread>

#include <atomic>

namespace cbct {

class ImageDispatcher : public QThread
{
    Q_OBJECT

public:
    struct Stats {
        quint64 received = 0;
        quint64 displayPushed = 0;
        quint64 analysisPushed = 0;
        quint64 writerPushed = 0;
        quint64 displayDropped = 0;
    };

    ImageDispatcher(int displayCapacity = 2, int analysisCapacity = 8, int writerCapacity = 8,
                    QObject *parent = nullptr);
    ~ImageDispatcher() override;

    /// 平板回调投递入口（生产者）
    BoundedChannel<FrameRef> *input() { return &m_input; }

    /// 三个消费者入口
    BoundedChannel<FrameRef> *display() { return &m_display; }
    BoundedChannel<FrameRef> *analysis() { return &m_analysis; }
    BoundedChannel<FrameRef> *writer() { return &m_writer; }

    void setAnalysisEnabled(bool enabled) { m_analysisEnabled = enabled; }
    void setWriterEnabled(bool enabled) { m_writerEnabled = enabled; }

    /// 启动/停止分发线程（停止时唤醒所有阻塞的 push）
    void startDispatch();
    void stopDispatch();

    /// 新一轮扫描：清空队列与统计
    void resetForScan();

    /// 三条下游队列是否都已排空（Stopping 的判据之一）
    bool queuesDrained() const;

    Stats stats() const;

protected:
    void run() override;

private:
    BoundedChannel<FrameRef> m_input;
    BoundedChannel<FrameRef> m_display;
    BoundedChannel<FrameRef> m_analysis;
    BoundedChannel<FrameRef> m_writer;

    std::atomic<bool> m_analysisEnabled{false};
    std::atomic<bool> m_writerEnabled{false};

    mutable QMutex m_statsMutex;
    Stats m_stats;
};

} // namespace cbct

#endif // CBCT_IMAGE_DISPATCHER_H
