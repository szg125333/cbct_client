/**
 * @file projection_frame.h
 * @brief 一帧投影数据 + 共享引用类型（全链只保留一份像素）
 *
 * 设计要点：
 * - 帧是**不可变**的：分发出去用 shared_ptr<const>，两条消费者流互不篡改
 * - 像素来自 BufferPool 的固定块，shared_ptr 的 deleter 负责归还
 * - 帧自带 seq / 时间戳 / 实测角度：算法与落盘都不需要再去问 PLC
 * - **不存 8bit 显示图**：UI 需要显示时自己从 raw 转（省一份 2 MB/帧）
 */
#ifndef CBCT_PROJECTION_FRAME_H
#define CBCT_PROJECTION_FRAME_H

#include <cstdint>
#include <memory>
#include <vector>

namespace cbct {

/// 池块：一块定长像素缓冲 + 尺寸（池负责复用，不随帧释放）
struct FrameBuffer {
    std::vector<uint16_t> pixels;
    int width = 0;
    int height = 0;

    bool valid() const
    {
        return width > 0 && height > 0
               && pixels.size() >= static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }
};

/// 一帧投影
struct ProjectionFrame {
    uint32_t seq = 0;        ///< 序号（与 PLC triggerCount 对齐）
    int64_t timestampMs = 0; ///< 到达时刻（单调时钟）
    double angleDeg = 0.0;   ///< 实测角度（来自 PLC 角度环；未知时为配方推算值）
    bool angleFromPlc = false; ///< true=实测角度，false=配方推算（对齐失败时的兜底）
    std::shared_ptr<const FrameBuffer> buffer; ///< 像素（不可变）

    int width() const { return buffer ? buffer->width : 0; }
    int height() const { return buffer ? buffer->height : 0; }
};

/// 全链共享的帧引用（拷贝只加一次引用计数）
using FrameRef = std::shared_ptr<const ProjectionFrame>;

} // namespace cbct

#endif // CBCT_PROJECTION_FRAME_H
