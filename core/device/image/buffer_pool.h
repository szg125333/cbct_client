/**
 * @file buffer_pool.h
 * @brief 帧缓冲池：预分配固定块，全程复用（无 malloc/缺页/munmap）
 *
 * 为什么需要：每帧 4.14 MB，若每帧新分配会带来 ~0.5~1.5 ms 的缺页开销
 * （40 fps 下白烧 4% CPU）。池化后运行期零分配。
 *
 * 生命周期：acquire() 拿到的 shared_ptr 一旦全部释放，块自动归还池。
 * 池空时 acquire 阻塞（这就是全局背压点），可用超时避免无限等待。
 */
#ifndef CBCT_BUFFER_POOL_H
#define CBCT_BUFFER_POOL_H

#include "device/image/projection_frame.h"

#include <QMutex>
#include <QWaitCondition>

#include <memory>
#include <vector>

namespace cbct {

class BufferPool
{
public:
    /**
     * @param blockCount 块数（建议 ≥ Σ队列容量 + 并发消费者数）
     * @param width/height 单块像素尺寸（0 表示尚未确定，首次 acquireFor 时设定）
     */
    BufferPool(int blockCount, int width, int height);
    ~BufferPool();

    BufferPool(const BufferPool &) = delete;
    BufferPool &operator=(const BufferPool &) = delete;

    /// 尺寸改变时重建池（例如配方换了分辨率）；只能在无在飞帧时调用
    void reconfigure(int blockCount, int width, int height);

    /// 取一块（阻塞，timeoutMs<0 表示一直等）；超时/abort 返回 nullptr
    std::shared_ptr<FrameBuffer> acquire(int timeoutMs = -1);

    /// 非阻塞取一块；池空返回 nullptr
    std::shared_ptr<FrameBuffer> tryAcquire();

    int capacity() const { return m_blockCount; }
    int freeCount() const;
    int inUseCount() const;

    /// 唤醒所有等待者并拒绝后续 acquire（停止采集时用）
    void abort();
    void reopen();

    int width() const { return m_width; }
    int height() const { return m_height; }

private:
    void release(FrameBuffer *block);
    void buildBlocks();

    mutable QMutex m_mutex;
    QWaitCondition m_available;
    std::vector<std::unique_ptr<FrameBuffer>> m_blocks;
    std::vector<FrameBuffer *> m_free;
    int m_blockCount;
    int m_width;
    int m_height;
    bool m_aborted = false;
};

} // namespace cbct

#endif // CBCT_BUFFER_POOL_H
