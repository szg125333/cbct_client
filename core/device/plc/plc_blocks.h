/**
 * @file plc_blocks.h
 * @brief PLC 通信契约：三个数据块结构体 + 地址规划 + 位定义 + 序列化
 *
 * 分层定位：
 * - 本文件是客户端与云端 PLC 模拟器之间的**唯一契约真源**
 * - 纯数据 + 纯函数，不依赖网络、UI、VTK
 * - 加字段只改结构体，不需要重排寄存器表
 *
 * 寄存器语义（Modbus）：
 * - 16-bit / 寄存器；32-bit 值占两个寄存器，**高字在前（大端）**
 * - 角度单位 milli-degree（×1000，i32），速度单位 milli-deg/s（×1000，i32）
 */
#ifndef CBCT_PLC_BLOCKS_H
#define CBCT_PLC_BLOCKS_H

#include <QMetaType>
#include <QVector>

#include <cstdint>

namespace cbct {
namespace plc {

// ---------------------------------------------------------------- 地址规划

/// Holding 区：状态块起始地址 / 寄存器数（FC16 每拍写）
constexpr uint16_t kCmdAddr = 0;
constexpr uint16_t kCmdRegs = 4;

/// Holding 区：参数块起始地址 / 寄存器数（FC16 仅 Preparing 写）
/// 11 个寄存器：目标角(2) + 速度(2) + kv + ma + 曝光 + 起始角(2) + 计划帧数 + crc
constexpr uint16_t kParamAddr = 4;
constexpr uint16_t kParamRegs = 11;

/// Input 区：反馈块起始地址 / 寄存器数（FC04 每拍读）
constexpr uint16_t kStatusAddr = 0;
constexpr uint16_t kStatusRegs = 35;

/// 角度环形缓冲深度：40 fps 下每拍（50 ms）只进 2 帧，8 项留 4 倍余量
constexpr int kTraceDepth = 8;

// ---------------------------------------------------------------- 位定义

/// 命令字位（PlcCommandBlock::commandBits）
enum CommandBit : uint16_t {
    CmdStart = 1u << 0,          ///< 开始运动/扫描
    CmdStop = 1u << 1,           ///< 有序停止
    CmdReset = 1u << 2,          ///< 复位（清故障，回 Idle）
    CmdHome = 1u << 3,           ///< 回零
    CmdExposureEnable = 1u << 4, ///< 曝光使能（射线门控）
    CmdQuickStop = 1u << 5,      ///< 快速停止（最大减速度）
    CmdAbort = 1u << 6,          ///< 急停：断伺服使能
};

/// PLC 自述状态位（PlcStatusBlock::state）
enum PlcStatusBit : uint16_t {
    PlcRunning = 1u << 0,       ///< 轴在运动
    PlcInPosition = 1u << 1,    ///< 已到位
    PlcHomingDone = 1u << 2,    ///< 回零完成
    PlcServoEnabled = 1u << 3,  ///< 伺服使能
    PlcInterlockOk = 1u << 4,   ///< 联锁链正常
    PlcEstopPressed = 1u << 5,  ///< 急停按下
    PlcFault = 1u << 6,         ///< 设备故障（细节见 faultCode）
};

// ---------------------------------------------------------------- 数据块

#pragma pack(push, 1)

/// 角度环单项：触发序号 + 该触发瞬间锁存的编码器角度
struct TraceItem {
    uint16_t idx = 0;
    int32_t angleMilliDeg = 0;
};

/// ① 反馈块：PLC → 客户端，每拍只读（35 个寄存器 / 70 B）
struct PlcStatusBlock {
    uint16_t state = 0;         ///< 位域见 PlcStatusBit
    uint16_t faultCode = 0;     ///< 设备故障码（0 = 无）
    uint16_t heartbeatIn = 0;   ///< PLC 扫描计数，每次扫描 +1（u16 回绕）
    int32_t angleMilliDeg = 0;  ///< 当前实测角度
    int32_t velocityMilliDegS = 0; ///< 当前角速度
    uint32_t triggerCount = 0;  ///< 累计触发出帧数，单调递增
    uint16_t traceHead = 0;     ///< 环形写指针（下一写入位置）0..kTraceDepth-1
    uint16_t traceTotal = 0;    ///< 累计写入项数（u16 回绕，比较按模 65536）
    TraceItem trace[kTraceDepth] = {};
};

/// ② 状态块：客户端 → PLC，每拍写（4 个寄存器 / 8 B）
struct PlcCommandBlock {
    uint16_t hostState = 0;   ///< 上位机状态码（唯一的状态值）
    uint16_t commandBits = 0; ///< 位域见 CommandBit
    uint32_t heartbeatOut = 0;///< 客户端每拍 +1，供 PLC 判上位机存活
};

/// ③ 参数块：客户端 → PLC，仅 Preparing 下发一次（11 个寄存器 / 22 B）
struct PlcParamBlock {
    int32_t targetAngleMilliDeg = 0;
    int32_t speedMilliDegS = 0;
    uint16_t kv = 0;
    uint16_t ma = 0;
    uint16_t exposureMs = 0;
    int32_t startAngleMilliDeg = 0; ///< 本次扫描起始角（服务端归位目标）
    uint16_t expectedFrames = 0;    ///< 计划帧数（服务端据此算触发角步长，0 = 用服务端配置）
    uint16_t crc16 = 0;             ///< 前 10 个寄存器的 CRC-16/MODBUS
};

#pragma pack(pop)

static_assert(sizeof(TraceItem) == 6, "TraceItem 必须为 6 字节");
static_assert(sizeof(PlcStatusBlock) == 70, "PlcStatusBlock 必须为 70 字节（35 寄存器）");
static_assert(sizeof(PlcCommandBlock) == 8, "PlcCommandBlock 必须为 8 字节（4 寄存器）");
static_assert(sizeof(PlcParamBlock) == 22, "PlcParamBlock 必须为 22 字节（11 寄存器）");

// ---------------------------------------------------------------- 快照

/**
 * @struct PlcSnapshot
 * @brief 一次读回的一致视图（反馈块 + 健康度信息）
 *
 * 供扫描状态机消费。valid=false 表示本拍读失败，此时 status 为上一次的旧值。
 */
struct PlcSnapshot {
    bool valid = false;      ///< 本拍是否成功读到反馈块
    int64_t capturedAtMs = 0;///< 读到时刻（单调时钟 ms）
    PlcStatusBlock status;   ///< 反馈块内容（valid=false 时为旧值）
};

// ---------------------------------------------------------------- 序列化

/// 命令块 → 4 个寄存器（高字在前）
QVector<quint16> commandToRegisters(const PlcCommandBlock &block);

/// 参数块 → 8 个寄存器（含计算好的 crc16，高字在前）
QVector<quint16> paramToRegisters(const PlcParamBlock &block);

/// 8 个寄存器 → 参数块（用于回读比对，不校验 crc）
bool paramFromRegisters(const QVector<quint16> &regs, PlcParamBlock *out);

/// 35 个寄存器 → 反馈块
bool statusFromRegisters(const QVector<quint16> &regs, PlcStatusBlock *out);

/// 按契约重算参数块 CRC（写入与回读两侧共用）
quint16 computeParamCrc(const PlcParamBlock &block);

/// CRC-16/MODBUS（poly 0xA001，初值 0xFFFF，逐字节小端）
quint16 crc16Modbus(const quint8 *data, int length);

} // namespace plc
} // namespace cbct

// 跨线程投递参数块需要元类型
Q_DECLARE_METATYPE(cbct::plc::PlcParamBlock)

#endif // CBCT_PLC_BLOCKS_H
