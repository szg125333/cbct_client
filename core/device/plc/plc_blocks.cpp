#include "device/plc/plc_blocks.h"

#include <QByteArray>

namespace cbct {
namespace plc {

namespace {

/// 追加一个 16-bit 寄存器
void appendU16(QVector<quint16> &regs, quint16 v)
{
    regs.append(v);
}

/// 追加一个 32-bit 值：高字在前
void appendI32(QVector<quint16> &regs, qint32 v)
{
    const quint32 u = static_cast<quint32>(v);
    regs.append(static_cast<quint16>((u >> 16) & 0xFFFFu));
    regs.append(static_cast<quint16>(u & 0xFFFFu));
}

/// 读取一个 32-bit 值：高字在前
qint32 readI32(const QVector<quint16> &regs, int index)
{
    const quint32 hi = regs.at(index);
    const quint32 lo = regs.at(index + 1);
    return static_cast<qint32>((hi << 16) | lo);
}

quint16 readU16(const QVector<quint16> &regs, int index)
{
    return regs.at(index);
}

/// 把寄存器序列化为线上字节序（每寄存器高字节在前），供 CRC 使用
QByteArray registersToBytes(const QVector<quint16> &regs)
{
    QByteArray bytes;
    bytes.reserve(regs.size() * 2);
    for (quint16 r : regs) {
        bytes.append(static_cast<char>((r >> 8) & 0xFF));
        bytes.append(static_cast<char>(r & 0xFF));
    }
    return bytes;
}

} // namespace

quint16 crc16Modbus(const quint8 *data, int length)
{
    quint16 crc = 0xFFFF;
    for (int i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 1u) {
                crc = static_cast<quint16>((crc >> 1) ^ 0xA001u);
            } else {
                crc = static_cast<quint16>(crc >> 1);
            }
        }
    }
    return crc;
}

quint16 computeParamCrc(const PlcParamBlock &block)
{
    // crc16 字段不参与自身计算：先把前 10 个寄存器序列化再算
    QVector<quint16> regs;
    regs.reserve(kParamRegs);
    appendI32(regs, block.targetAngleMilliDeg);
    appendI32(regs, block.speedMilliDegS);
    appendU16(regs, block.kv);
    appendU16(regs, block.ma);
    appendU16(regs, block.exposureMs);
    appendI32(regs, block.startAngleMilliDeg);
    appendU16(regs, block.expectedFrames);

    const QByteArray bytes = registersToBytes(regs);
    return crc16Modbus(reinterpret_cast<const quint8 *>(bytes.constData()), bytes.size());
}

QVector<quint16> commandToRegisters(const PlcCommandBlock &block)
{
    QVector<quint16> regs;
    regs.reserve(kCmdRegs);
    appendU16(regs, block.hostState);
    appendU16(regs, block.commandBits);
    appendI32(regs, static_cast<qint32>(block.heartbeatOut));
    return regs;
}

QVector<quint16> paramToRegisters(const PlcParamBlock &block)
{
    QVector<quint16> regs;
    regs.reserve(kParamRegs);
    appendI32(regs, block.targetAngleMilliDeg);
    appendI32(regs, block.speedMilliDegS);
    appendU16(regs, block.kv);
    appendU16(regs, block.ma);
    appendU16(regs, block.exposureMs);
    appendI32(regs, block.startAngleMilliDeg);
    appendU16(regs, block.expectedFrames);
    appendU16(regs, computeParamCrc(block));
    return regs;
}

bool paramFromRegisters(const QVector<quint16> &regs, PlcParamBlock *out)
{
    if (!out || regs.size() < kParamRegs) {
        return false;
    }
    out->targetAngleMilliDeg = readI32(regs, 0);
    out->speedMilliDegS = readI32(regs, 2);
    out->kv = readU16(regs, 4);
    out->ma = readU16(regs, 5);
    out->exposureMs = readU16(regs, 6);
    out->startAngleMilliDeg = readI32(regs, 7);
    out->expectedFrames = readU16(regs, 9);
    out->crc16 = readU16(regs, 10);
    return true;
}

bool statusFromRegisters(const QVector<quint16> &regs, PlcStatusBlock *out)
{
    if (!out || regs.size() < kStatusRegs) {
        return false;
    }

    out->state = readU16(regs, 0);
    out->faultCode = readU16(regs, 1);
    out->heartbeatIn = readU16(regs, 2);
    out->angleMilliDeg = readI32(regs, 3);
    out->velocityMilliDegS = readI32(regs, 5);
    out->triggerCount = static_cast<quint32>(readI32(regs, 7));
    out->traceHead = readU16(regs, 9);
    out->traceTotal = readU16(regs, 10);

    int offset = 11;
    for (int i = 0; i < kTraceDepth; ++i) {
        out->trace[i].idx = readU16(regs, offset);
        out->trace[i].angleMilliDeg = readI32(regs, offset + 1);
        offset += 3;
    }
    return true;
}

} // namespace plc
} // namespace cbct
