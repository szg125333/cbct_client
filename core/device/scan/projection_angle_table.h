/**
 * @file projection_angle_table.h
 * @brief 主机侧「帧序号 → 实测角度」表：从 PLC 角度环增量取用 + 缺帧统计
 *
 * 为什么需要：PLC 的 traceRing 只有 8 项（传输窗口），
 * 720 帧的完整角度表必须由客户端自己维护，供对齐、进度与 manifest 使用。
 *
 * 分层定位：纯数据 + 纯逻辑，不依赖网络/UI。
 */
#ifndef CBCT_PROJECTION_ANGLE_TABLE_H
#define CBCT_PROJECTION_ANGLE_TABLE_H

#include "device/plc/plc_blocks.h"

#include <cstdint>
#include <vector>

namespace cbct {

class ProjectionAngleTable
{
public:
    /// 开始一次新扫描：清空并记录计划帧数
    void reset(uint32_t expectedFrames);

    /// 记录基线（进入 Acquiring 时的 traceTotal）：此前写入的角度环不算本次
    void setBaseline(uint16_t traceTotal);

    /**
     * @brief 从 PLC 角度环增量取用
     * @param ring  环数组
     * @param depth 环深度
     * @param head  写指针（下一写入位置）
     * @param total 累计写入项数（u16，回绕）
     * @return 本次新增条数
     *
     * 首次调用（未设基线时）自动建立基线并返回 0。
     * 若两次调用之间的项数超过环深（被覆盖），超出部分计为缺帧。
     */
    int consume(const plc::TraceItem *ring, int depth, uint16_t head, uint16_t total);

    /// 直接追加一条（离线测试/无环场景）
    void append(uint32_t triggerIndex, int32_t angleMilliDeg);

    bool has(uint32_t triggerIndex) const;
    bool angleMilliDeg(uint32_t triggerIndex, int32_t *out) const;

    /// 已收到条数
    uint32_t receivedCount() const { return m_received; }
    /// 出现过的最大序号 + 1（等价于「已知应有的条数」）
    uint32_t spanCount() const { return m_span; }
    /// 缺失条数 = span - received
    uint32_t droppedCount() const;
    /// 缺失比例（0..1）
    double droppedRatio() const;

    /// 首/末有效项角度（度）；无数据返回 0
    double firstAngleDeg() const;
    double lastAngleDeg() const;

    uint32_t expectedFrames() const { return m_expected; }

private:
    void ensureSize(uint32_t triggerIndex);

    std::vector<int32_t> m_angles; ///< 按序号存角度（milli-degree）
    std::vector<uint8_t> m_valid;  ///< 该序号是否已知
    uint32_t m_expected = 0;       ///< 计划帧数
    uint32_t m_received = 0;       ///< 已收到条数
    uint32_t m_span = 0;           ///< 最大序号 + 1
    uint16_t m_consumedTotal = 0;  ///< 已消费到的 traceTotal
    bool m_firstIndexSet = false;  ///< 是否已记录首个触发序号（用于归一化）
    uint32_t m_firstIndex = 0;     ///< 本次扫描的首个触发序号
    bool m_baselineSet = false;    ///< 是否已建立消费基线
    uint32_t m_overwritten = 0;    ///< 因环覆盖而丢失的条数
};

} // namespace cbct

#endif // CBCT_PROJECTION_ANGLE_TABLE_H
