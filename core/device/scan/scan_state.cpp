#include "device/scan/scan_state.h"

namespace cbct {

HostStateCode toHostStateCode(ScanState state)
{
    switch (state) {
    case ScanState::Idle:
    case ScanState::Finished:
        return HostStateCode::Idle;
    case ScanState::Homing:
    case ScanState::ParamWriting:
        return HostStateCode::Preparing;
    case ScanState::Ready:
        return HostStateCode::Ready;
    case ScanState::Acquiring:
        return HostStateCode::Acquiring;
    case ScanState::Stopping:
        return HostStateCode::Stopping;
    case ScanState::Fault:
        return HostStateCode::Error;
    }
    return HostStateCode::Idle;
}

const char *scanStateName(ScanState state)
{
    switch (state) {
    case ScanState::Idle:
        return "Idle";
    case ScanState::Homing:
        return "Homing";
    case ScanState::ParamWriting:
        return "ParamWriting";
    case ScanState::Ready:
        return "Ready";
    case ScanState::Acquiring:
        return "Acquiring";
    case ScanState::Stopping:
        return "Stopping";
    case ScanState::Finished:
        return "Finished";
    case ScanState::Fault:
        return "Fault";
    }
    return "Unknown";
}

QString scanStateText(ScanState state)
{
    switch (state) {
    case ScanState::Idle:
        return QStringLiteral("空闲");
    case ScanState::Homing:
        return QStringLiteral("回零中");
    case ScanState::ParamWriting:
        return QStringLiteral("参数写入");
    case ScanState::Ready:
        return QStringLiteral("就绪");
    case ScanState::Acquiring:
        return QStringLiteral("采集中");
    case ScanState::Stopping:
        return QStringLiteral("停止中");
    case ScanState::Finished:
        return QStringLiteral("已完成");
    case ScanState::Fault:
        return QStringLiteral("故障");
    }
    return QStringLiteral("未知");
}

QString scanFaultText(uint16_t code)
{
    switch (static_cast<ScanFaultCode>(code)) {
    case ScanFaultCode::None:
        return QStringLiteral("无");
    case ScanFaultCode::CommTimeout:
        return QStringLiteral("通信超时");
    case ScanFaultCode::ServoNotEnabled:
        return QStringLiteral("伺服未使能");
    case ScanFaultCode::InterlockOpen:
        return QStringLiteral("联锁断开");
    case ScanFaultCode::EmergencyStop:
        return QStringLiteral("急停按下");
    case ScanFaultCode::HomingTimeout:
        return QStringLiteral("回零超时");
    case ScanFaultCode::LimitReached:
        return QStringLiteral("触发限位");
    case ScanFaultCode::MotionDeviation:
        return QStringLiteral("运动超差");
    case ScanFaultCode::DroppedFrames:
        return QStringLiteral("掉帧超限");
    case ScanFaultCode::DetectorError:
        return QStringLiteral("平板采图失败");
    case ScanFaultCode::DiskUnavailable:
        return QStringLiteral("落盘不可用");
    case ScanFaultCode::FrameWatchdog:
        return QStringLiteral("帧超时");
    case ScanFaultCode::ParamApplyFailed:
        return QStringLiteral("参数下发失败");
    case ScanFaultCode::PrepareTimeout:
        return QStringLiteral("准备超时");
    default:
        break;
    }
    if (code >= static_cast<uint16_t>(ScanFaultCode::PlcFaultBase)) {
        const uint16_t deviceCode = static_cast<uint16_t>(code
                                                          - static_cast<uint16_t>(
                                                              ScanFaultCode::PlcFaultBase));
        return QStringLiteral("设备故障（PLC 码 %1）").arg(deviceCode);
    }
    return QStringLiteral("未知故障（%1）").arg(code);
}

const char *stopKindName(StopKind kind)
{
    switch (kind) {
    case StopKind::None:
        return "none";
    case StopKind::Orderly:
        return "orderly";
    case StopKind::Quick:
        return "quick";
    case StopKind::Abort:
        return "abort";
    }
    return "unknown";
}

} // namespace cbct
