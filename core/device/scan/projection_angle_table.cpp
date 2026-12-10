#include "device/scan/projection_angle_table.h"

#include <algorithm>

namespace cbct {

void ProjectionAngleTable::reset(uint32_t expectedFrames)
{
    m_angles.clear();
    m_valid.clear();
    m_expected = expectedFrames;
    m_received = 0;
    m_span = 0;
    m_consumedTotal = 0;
    m_baselineSet = false;
    m_overwritten = 0;
    m_firstIndexSet = false;
    m_firstIndex = 0;
}

void ProjectionAngleTable::setBaseline(uint16_t traceTotal)
{
    m_consumedTotal = traceTotal;
    m_baselineSet = true;
}

void ProjectionAngleTable::ensureSize(uint32_t triggerIndex)
{
    const std::size_t want = static_cast<std::size_t>(triggerIndex) + 1;
    if (m_angles.size() < want) {
        m_angles.resize(want, 0);
        m_valid.resize(want, 0);
    }
}

void ProjectionAngleTable::append(uint32_t triggerIndex, int32_t angleMilliDeg)
{
    // 归一化：PLC 的触发序号是全局单调的，每次扫描要换算成「本次第几帧」
    if (!m_firstIndexSet) {
        m_firstIndex = triggerIndex;
        m_firstIndexSet = true;
    }
    if (triggerIndex < m_firstIndex) {
        return; // 上一轮扫描的残留
    }
    triggerIndex -= m_firstIndex;

    ensureSize(triggerIndex);
    if (m_valid[triggerIndex] == 0) {
        m_valid[triggerIndex] = 1;
        ++m_received;
    }
    m_angles[triggerIndex] = angleMilliDeg;
    m_span = std::max(m_span, triggerIndex + 1);
}

int ProjectionAngleTable::consume(const plc::TraceItem *ring, int depth, uint16_t head,
                                  uint16_t total)
{
    if (!ring || depth <= 0) {
        return 0;
    }

    if (!m_baselineSet) {
        // 首拍：把当前累计量作为基线，避免把上一次扫描的残留算进本次
        setBaseline(total);
        return 0;
    }

    // u16 回绕安全：无符号相减即为增量
    const uint16_t rawDelta = static_cast<uint16_t>(total - m_consumedTotal);
    if (rawDelta == 0) {
        return 0;
    }

    int newCount = static_cast<int>(rawDelta);
    if (newCount > depth) {
        // 两次读取之间写入超过环深 → 中间项已被覆盖
        m_overwritten += static_cast<uint32_t>(newCount - depth);
        newCount = depth;
    }

    const int headIndex = static_cast<int>(head);
    for (int j = 0; j < newCount; ++j) {
        int pos = (headIndex - newCount + j) % depth;
        if (pos < 0) {
            pos += depth;
        }
        append(ring[pos].idx, ring[pos].angleMilliDeg);
    }

    m_consumedTotal = total;
    return newCount;
}

bool ProjectionAngleTable::has(uint32_t triggerIndex) const
{
    return triggerIndex < m_valid.size() && m_valid[triggerIndex] != 0;
}

bool ProjectionAngleTable::angleMilliDeg(uint32_t triggerIndex, int32_t *out) const
{
    if (!out || !has(triggerIndex)) {
        return false;
    }
    *out = m_angles[triggerIndex];
    return true;
}

uint32_t ProjectionAngleTable::droppedCount() const
{
    const uint32_t missing = (m_span > m_received) ? (m_span - m_received) : 0;
    return missing + m_overwritten;
}

double ProjectionAngleTable::droppedRatio() const
{
    const uint32_t total = m_received + droppedCount();
    if (total == 0) {
        return 0.0;
    }
    return static_cast<double>(droppedCount()) / static_cast<double>(total);
}

double ProjectionAngleTable::firstAngleDeg() const
{
    for (std::size_t i = 0; i < m_valid.size(); ++i) {
        if (m_valid[i] != 0) {
            return static_cast<double>(m_angles[i]) / 1000.0;
        }
    }
    return 0.0;
}

double ProjectionAngleTable::lastAngleDeg() const
{
    for (std::size_t i = m_valid.size(); i > 0; --i) {
        if (m_valid[i - 1] != 0) {
            return static_cast<double>(m_angles[i - 1]) / 1000.0;
        }
    }
    return 0.0;
}

} // namespace cbct
