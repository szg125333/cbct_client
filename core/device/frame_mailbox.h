/**
 * @file frame_mailbox.h
 * @brief 兼容别名：帧邮箱已泛化为 BoundedChannel，帧结构迁到 projection_frame.h
 *
 * 新代码请直接使用 ImageDispatcher 的 display()/analysis()/writer() 通道。
 */
#ifndef CBCT_FRAME_MAILBOX_H
#define CBCT_FRAME_MAILBOX_H

#include "device/image/bounded_channel.h"
#include "device/image/projection_frame.h"

namespace cbct {

/// 显示用帧通道（DropOldest 语义由使用方指定）
using FrameMailbox = BoundedChannel<FrameRef>;

} // namespace cbct

#endif // CBCT_FRAME_MAILBOX_H
