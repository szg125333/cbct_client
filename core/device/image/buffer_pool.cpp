#include "device/image/buffer_pool.h"

#include <QMutexLocker>

#include <algorithm>

namespace cbct {

BufferPool::BufferPool(int blockCount, int width, int height)
    : m_blockCount(blockCount > 0 ? blockCount : 1)
    , m_width(width > 0 ? width : 1440)
    , m_height(height > 0 ? height : 1440)
{
    buildBlocks();
}

BufferPool::~BufferPool()
{
    abort();
}

void BufferPool::buildBlocks()
{
    m_blocks.clear();
    m_free.clear();
    m_blocks.reserve(static_cast<std::size_t>(m_blockCount));
    m_free.reserve(static_cast<std::size_t>(m_blockCount));

    const std::size_t pixels =
        static_cast<std::size_t>(m_width) * static_cast<std::size_t>(m_height);
    for (int i = 0; i < m_blockCount; ++i) {
        auto block = std::unique_ptr<FrameBuffer>(new FrameBuffer());
        // 一次性分配 + 触碰（真正写入由第一帧完成，这里 resize 已保证容量）
        block->width = m_width;
        block->height = m_height;
        block->pixels.resize(pixels);
        m_free.push_back(block.get());
        m_blocks.push_back(std::move(block));
    }
}

void BufferPool::reconfigure(int blockCount, int width, int height)
{
    {
        QMutexLocker locker(&m_mutex);
        m_blockCount = blockCount > 0 ? blockCount : 1;
        m_width = width > 0 ? width : m_width;
        m_height = height > 0 ? height : m_height;
        buildBlocks();
    }
    m_available.wakeAll();
}

void BufferPool::release(FrameBuffer *block)
{
    if (!block) {
        return;
    }
    {
        QMutexLocker locker(&m_mutex);
        m_free.push_back(block);
    }
    m_available.wakeOne();
}

std::shared_ptr<FrameBuffer> BufferPool::acquire(int timeoutMs)
{
    FrameBuffer *block = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        if (m_free.empty() && timeoutMs != 0) {
            if (timeoutMs < 0) {
                while (m_free.empty() && !m_aborted) {
                    m_available.wait(&m_mutex);
                }
            } else {
                while (m_free.empty() && !m_aborted) {
                    if (!m_available.wait(&m_mutex, static_cast<unsigned long>(timeoutMs))) {
                        break;
                    }
                }
            }
        }
        if (m_aborted || m_free.empty()) {
            return nullptr;
        }
        block = m_free.back();
        m_free.pop_back();
    }

    // 自定义 deleter：归还池，不真正释放内存
    return std::shared_ptr<FrameBuffer>(block, [this](FrameBuffer *b) { release(b); });
}

std::shared_ptr<FrameBuffer> BufferPool::tryAcquire()
{
    return acquire(0);
}

int BufferPool::freeCount() const
{
    QMutexLocker locker(&m_mutex);
    return static_cast<int>(m_free.size());
}

int BufferPool::inUseCount() const
{
    QMutexLocker locker(&m_mutex);
    return m_blockCount - static_cast<int>(m_free.size());
}

void BufferPool::abort()
{
    {
        QMutexLocker locker(&m_mutex);
        m_aborted = true;
    }
    m_available.wakeAll();
}

void BufferPool::reopen()
{
    QMutexLocker locker(&m_mutex);
    m_aborted = false;
}

} // namespace cbct
