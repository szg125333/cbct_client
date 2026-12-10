/**
 * @file scan_state.h
 * @brief 扫描编排的状态、停止类型、故障码与对外状态码映射
 *
 * 分层定位：纯枚举 + 纯函数，不依赖网络/UI/VTK。
 * 「状态码只有一个」：由 ScanSequencer 持有，本文件只定义取值与映射。
 */
#ifndef CBCT_SCAN_STATE_H
#define CBCT_SCAN_STATE_H

#include <QString>

#include <cstdint>

namespace cbct {

/**
 * @enum ScanState
 * @brief 扫描编排内部状态（8 态）
 *
 * Idle → Homing → ParamWriting → Ready → Acquiring → Stopping → Finished → Idle
 *
 * 状态码即「走到哪一步」：参数写入是独立状态，写完才进 Ready。
 * 任何状态在故障/心跳超时/联锁断开时 → Fault（锁存首因）
 */
enum class ScanState {
    Idle,      ///< 空闲
    Homing,       ///< 回零中
    ParamWriting, ///< 参数写入：写参数块 → 回读校验 → 一致才离开
    Ready,     ///< 就绪待命（曝光已使能，等 start）
    Acquiring, ///< 采集中
    Stopping,  ///< 停止/收尾中
    Finished,  ///< 本次扫描已收尾
    Fault,     ///< 故障（锁存首因，需人工 reset）
};

/**
 * @enum HostStateCode
 * @brief 对外发布给 PLC 的状态码（6 个）
 *
 * 内部 8 态压缩成 6 个：Homing 归入 Preparing，Finished 归入 Idle。
 * PLC 只需要知道「上位机在做什么」，不需要内部细分。
 */
enum class HostStateCode : uint16_t {
    Idle = 0,
    Preparing = 1,
    Ready = 2,
    Acquiring = 3,
    Stopping = 4,
    Error = 5,
};

/// 内部状态 → 对外状态码
HostStateCode toHostStateCode(ScanState state);

/**
 * @enum ScanFaultCode
 * @brief 故障码（只锁存首因）
 *
 * 1..8 与 PLC 契约共用；21 以上是客户端本地原因，只进日志与 manifest，
 * 不写入 PLC 的状态值（跨系统只传状态、不传原因）。
 */
enum class ScanFaultCode : uint16_t {
    None = 0,

    // —— 与 PLC 契约共用（§2 故障码约定）——
    CommTimeout = 1,     ///< 通信超时/中断
    ServoNotEnabled = 2, ///< 伺服未使能
    InterlockOpen = 3,   ///< 联锁断开
    EmergencyStop = 4,   ///< 急停
    HomingTimeout = 5,   ///< 回零超时
    LimitReached = 6,    ///< 限位
    MotionDeviation = 7, ///< 运动超差
    DroppedFrames = 8,   ///< 掉帧超限

    // —— 客户端本地原因 ——
    DetectorError = 21,    ///< 平板读帧失败
    DiskUnavailable = 22,  ///< 落盘不可用（空间不足/写失败/带宽不足）
    FrameWatchdog = 23,    ///< 帧看门狗超时（没有消息也是故障）
    ParamApplyFailed = 24, ///< 参数下发失败
    PrepareTimeout = 25,   ///< 准备阶段超时

    PlcFaultBase = 100, ///< 100 + plcFaultCode：因设备故障而停
};

/// 停止类型（可升级不可降级）
enum class StopKind {
    None = 0,
    Orderly, ///< 有序停止：正常减速，完整排空
    Quick,   ///< 快速停止：最大减速度，有限排空
    Abort,   ///< 急停：断使能，放弃排空
};

/// 停止请求（任何线程投递，只有 plc-worker 的状态机消费）
struct StopRequest {
    StopKind kind = StopKind::None;
    uint16_t code = 0;      ///< ScanFaultCode 或 100+plcFault
    const char *source = "";///< "operator" / "detector" / "plc" / "watchdog" / "writer"
    int64_t atMs = 0;
};

/// 一次扫描的汇总（写 manifest / 检测记录用）
struct ScanSummary {
    bool valid = false;
    uint32_t framesReceived = 0;
    uint32_t framesExpected = 0;
    uint32_t droppedFrames = 0;
    double firstAngleDeg = 0.0;
    double lastAngleDeg = 0.0;
    int64_t startedAtMs = 0;
    int64_t finishedAtMs = 0;
    StopKind stopKind = StopKind::None;
    uint16_t faultCode = 0;
    QString note;
};

/// 状态下标（日志用英文名）
const char *scanStateName(ScanState state);

/// 状态中文文案（UI 用）
QString scanStateText(ScanState state);

/// 故障码中文文案
QString scanFaultText(uint16_t code);

/// 停止类型中文文案
const char *stopKindName(StopKind kind);

} // namespace cbct

#endif // CBCT_SCAN_STATE_H
