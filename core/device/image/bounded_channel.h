/**
 * @file bounded_channel.h
 * @brief 有界线程安全队列（生产者-消费者），带两种「满了怎么办」策略
 *
 * 两种策略是刻意分开的，因为两类消费者语义相反：
 * - Block      ：满了让生产者等（算法 / 落盘，不能丢帧）
 * - DropOldest ：满了丢最旧的（显示，只关心当前画面）
 *
 * push/pop 都支持超时，abort() 可唤醒所有等待者（停止采集时用）。
 */
#ifndef CBCT_BOUNDED_CHANNEL_H
#define CBCT_BOUNDED_CHANNEL_H

#include <QMutex>
#include <QMutexLocker>
#include <QWaitCondition>

#include <deque>
#include <utility>

namespace cbct {

template <typename T>
class BoundedChannel
{
public:
    enum class Policy {
        Block,     ///< 满则等（默认）
        DropOldest ///< 满则丢最旧
    };

    explicit BoundedChannel(int capacity = 8, Policy policy = Policy::Block)
        : m_capacity(capacity > 0 ? capacity : 1)
        , m_policy(policy)
    {
    }

    /**
     * @brief 生产：入队
     * @param timeoutMs -1 表示一直等（Block 策略下），0 表示不等待
     * @return true 入队成功；false 超时/已 abort
     */
    bool push(T value, int timeoutMs = -1)
    {
        QMutexLocker locker(&m_mutex);
        if (m_aborted) {
            return false;
        }

        if (static_cast<int>(m_queue.size()) >= m_capacity) {
            if (m_policy == Policy::DropOldest) {
                m_queue.pop_front();
                ++m_dropped;
            } else {
                // Block：等待消费者腾出位置
                if (timeoutMs < 0) {
                    while (static_cast<int>(m_queue.size()) >= m_capacity && !m_aborted) {
                        m_notFull.wait(&m_mutex);
                    }
                } else {
                    while (static_cast<int>(m_queue.size()) >= m_capacity && !m_aborted) {
                        if (!m_notFull.wait(&m_mutex, static_cast<unsigned long>(timeoutMs))) {
                            break;
                        }
                    }
                }
                if (m_aborted) {
                    return false;
                }
                if (static_cast<int>(m_queue.size()) >= m_capacity) {
                    return false; // 超时
                }
            }
        }

        m_queue.push_back(std::move(value));
        m_notEmpty.wakeOne();
        return true;
    }

    /// 消费：非阻塞
    bool tryPop(T &out)
    {
        QMutexLocker locker(&m_mutex);
        if (m_queue.empty()) {
            return false;
        }
        out = std::move(m_queue.front());
        m_queue.pop_front();
        m_notFull.wakeOne();
        return true;
    }

    /// 消费：带超时阻塞
    bool pop(T &out, int timeoutMs)
    {
        QMutexLocker locker(&m_mutex);
        if (m_queue.empty() && timeoutMs != 0) {
            if (timeoutMs < 0) {
                while (m_queue.empty() && !m_aborted) {
                    m_notEmpty.wait(&m_mutex);
                }
            } else {
                while (m_queue.empty() && !m_aborted) {
                    if (!m_notEmpty.wait(&m_mutex, static_cast<unsigned long>(timeoutMs))) {
                        break;
                    }
                }
            }
        }
        if (m_queue.empty()) {
            return false;
        }
        out = std::move(m_queue.front());
        m_queue.pop_front();
        m_notFull.wakeOne();
        return true;
    }

    void clear()
    {
        QMutexLocker locker(&m_mutex);
        m_queue.clear();
        m_notFull.wakeAll();
    }

    /// 停止：清空 + 唤醒所有等待者，此后 push 直接丢弃
    void abort()
    {
        QMutexLocker locker(&m_mutex);
        m_aborted = true;
        m_queue.clear();
        m_notFull.wakeAll();
        m_notEmpty.wakeAll();
    }

    /// 新一轮开始前复位
    void reopen()
    {
        QMutexLocker locker(&m_mutex);
        m_aborted = false;
        m_queue.clear();
    }

    int size() const
    {
        QMutexLocker locker(&m_mutex);
        return static_cast<int>(m_queue.size());
    }

    int capacity() const { return m_capacity; }

    /// 因 DropOldest 被丢弃的条数
    quint64 droppedCount() const
    {
        QMutexLocker locker(&m_mutex);
        return m_dropped;
    }

    bool aborted() const
    {
        QMutexLocker locker(&m_mutex);
        return m_aborted;
    }

private:
    mutable QMutex m_mutex;
    QWaitCondition m_notFull;
    QWaitCondition m_notEmpty;
    std::deque<T> m_queue;
    int m_capacity;
    Policy m_policy;
    bool m_aborted = false;
    quint64 m_dropped = 0;
};

} // namespace cbct

#endif // CBCT_BOUNDED_CHANNEL_H
