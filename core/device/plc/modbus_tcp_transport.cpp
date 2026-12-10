#include "device/plc/modbus_tcp_transport.h"

#include "common/log_service.h"

#include <QDateTime>
#include <QTcpSocket>

namespace cbct {

namespace {

constexpr quint16 kProtocolId = 0;
constexpr quint8 kFuncReadHolding = 0x03;
constexpr quint8 kFuncReadInputs = 0x04;
constexpr quint8 kFuncWriteRegisters = 0x10;
constexpr int kMbapHeaderSize = 6; ///< 事务(2) + 协议(2) + 长度(2)

int64_t nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

void appendU16(QByteArray &out, quint16 v)
{
    out.append(static_cast<char>((v >> 8) & 0xFF));
    out.append(static_cast<char>(v & 0xFF));
}

quint16 readU16(const QByteArray &data, int offset)
{
    return static_cast<quint16>((static_cast<quint8>(data.at(offset)) << 8)
                                | static_cast<quint8>(data.at(offset + 1)));
}

} // namespace

ModbusTcpTransport::ModbusTcpTransport(QObject *parent)
    : IPlcTransport(parent)
    , m_socket(new QTcpSocket(this))
{
    connect(m_socket, &QTcpSocket::readyRead, this, &ModbusTcpTransport::onReadyRead);
    connect(m_socket, &QTcpSocket::connected, this, &ModbusTcpTransport::onSocketConnected);
    connect(m_socket, &QTcpSocket::disconnected, this, &ModbusTcpTransport::onSocketDisconnected);
    connect(m_socket, &QAbstractSocket::errorOccurred, this, &ModbusTcpTransport::onSocketError);
}

ModbusTcpTransport::~ModbusTcpTransport() = default;

void ModbusTcpTransport::connectToHost(const QString &host, quint16 port)
{
    if (m_socket->state() != QAbstractSocket::UnconnectedState) {
        return;
    }
    CBCT_LOG_INFO("device", "PLC 连接 {}:{}", host.toStdString(), port);
    m_socket->connectToHost(host, port);
}

void ModbusTcpTransport::disconnectFromHost()
{
    m_rx.clear();
    clearPending("主动断开");
    m_socket->abort();
}

bool ModbusTcpTransport::isConnected() const
{
    return m_socket->state() == QAbstractSocket::ConnectedState;
}

void ModbusTcpTransport::clearPending(const char *reason)
{
    if (m_readTransaction != 0 || m_writeTransaction != 0) {
        CBCT_LOG_DEBUG("device", "放弃在飞事务：{}", reason ? reason : "");
    }
    m_readTransaction = 0;
    m_writeTransaction = 0;
    m_readSinceMs = 0;
    m_writeSinceMs = 0;
    m_expectedCount = 0;
}

bool ModbusTcpTransport::hasPending(PendingKind kind) const
{
    if (kind == PendingKind::Read) {
        return m_readTransaction != 0;
    }
    if (kind == PendingKind::Write) {
        return m_writeTransaction != 0;
    }
    return false;
}

quint16 ModbusTcpTransport::transactionOf(PendingKind kind) const
{
    return (kind == PendingKind::Read) ? m_readTransaction : m_writeTransaction;
}

void ModbusTcpTransport::removePending(quint16 transaction)
{
    if (transaction != 0 && transaction == m_readTransaction) {
        m_readTransaction = 0;
        m_readSinceMs = 0;
        return;
    }
    if (transaction != 0 && transaction == m_writeTransaction) {
        m_writeTransaction = 0;
        m_writeSinceMs = 0;
    }
}

bool ModbusTcpTransport::busy() const
{
    return hasPending(PendingKind::Read) || hasPending(PendingKind::Write);
}

int64_t ModbusTcpTransport::pendingSinceMs() const
{
    const int64_t readSince = m_readSinceMs;
    const int64_t writeSince = m_writeSinceMs;
    if (readSince == 0) {
        return writeSince;
    }
    if (writeSince == 0) {
        return readSince;
    }
    return (readSince < writeSince) ? readSince : writeSince;
}

void ModbusTcpTransport::abortPending()
{
    clearPending("超时/放弃");
    m_rx.clear();
    // 半帧残留会破坏后续解析，直接断开让上层重连
    m_socket->abort();
}

bool ModbusTcpTransport::sendFrame(const QByteArray &pdu, PendingKind kind, quint16 expectedCount)
{
    if (!isConnected() || hasPending(kind)) {
        return false;
    }

    const quint16 transaction = m_nextTransaction++;
    if (m_nextTransaction == 0) {
        m_nextTransaction = 1;
    }

    QByteArray frame;
    frame.reserve(kMbapHeaderSize + 1 + pdu.size());
    appendU16(frame, transaction);
    appendU16(frame, kProtocolId);
    appendU16(frame, static_cast<quint16>(1 + pdu.size())); // unitId + PDU
    frame.append(static_cast<char>(m_unitId));
    frame.append(pdu);

    const qint64 written = m_socket->write(frame);
    if (written != frame.size()) {
        m_lastError = QStringLiteral("发送失败");
        return false;
    }

    if (kind == PendingKind::Read) {
        m_readTransaction = transaction;
        m_readSinceMs = nowMs();
        m_expectedCount = expectedCount;
    } else {
        m_writeTransaction = transaction;
        m_writeSinceMs = nowMs();
    }
    return true;
}

bool ModbusTcpTransport::beginReadInputs(quint16 address, quint16 count)
{
    QByteArray pdu;
    pdu.append(static_cast<char>(kFuncReadInputs));
    appendU16(pdu, address);
    appendU16(pdu, count);
    return sendFrame(pdu, PendingKind::Read, count);
}

bool ModbusTcpTransport::beginReadHolding(quint16 address, quint16 count)
{
    QByteArray pdu;
    pdu.append(static_cast<char>(kFuncReadHolding));
    appendU16(pdu, address);
    appendU16(pdu, count);
    return sendFrame(pdu, PendingKind::Read, count);
}

bool ModbusTcpTransport::beginWriteRegisters(quint16 address, const QVector<quint16> &registers)
{
    if (registers.isEmpty()) {
        return false;
    }
    QByteArray pdu;
    pdu.append(static_cast<char>(kFuncWriteRegisters));
    appendU16(pdu, address);
    appendU16(pdu, static_cast<quint16>(registers.size()));
    pdu.append(static_cast<char>(registers.size() * 2));
    for (quint16 reg : registers) {
        appendU16(pdu, reg);
    }
    return sendFrame(pdu, PendingKind::Write);
}

bool ModbusTcpTransport::takeReadResult(QVector<quint16> *out)
{
    if (!m_readReady) {
        return false;
    }
    m_readReady = false;
    if (out) {
        *out = m_readResult;
    }
    return true;
}

bool ModbusTcpTransport::takeWriteResult(bool *ok)
{
    if (!m_writeReady) {
        return false;
    }
    m_writeReady = false;
    if (ok) {
        *ok = m_writeOk;
    }
    return true;
}

void ModbusTcpTransport::onSocketConnected()
{
    m_lastError.clear();
    m_rx.clear();
    clearPending("连接建立");
    CBCT_LOG_INFO("device", "PLC 已连接");
    emit connected();
}

void ModbusTcpTransport::onSocketDisconnected()
{
    m_rx.clear();
    const bool hadWrite = hasPending(PendingKind::Write);
    clearPending("连接断开");
    // 断线时把在途写标记为失败，避免上层等待永不到来的响应
    if (hadWrite) {
        m_writeOk = false;
        m_writeReady = true;
    }
    CBCT_LOG_WARN("device", "PLC 连接断开");
    emit disconnected(QStringLiteral("连接断开"));
}

void ModbusTcpTransport::onSocketError(QAbstractSocket::SocketError error)
{
    Q_UNUSED(error);
    m_lastError = m_socket->errorString();
    CBCT_LOG_WARN("device", "PLC socket 错误：{}", m_lastError.toStdString());
}

bool ModbusTcpTransport::takeFrame(QByteArray *frame)
{
    if (m_rx.size() < kMbapHeaderSize + 1) {
        return false;
    }
    const quint16 length = readU16(m_rx, 4);
    const int total = kMbapHeaderSize + length;
    if (length == 0 || m_rx.size() < total) {
        return false;
    }
    *frame = m_rx.left(total);
    m_rx.remove(0, total);
    return true;
}

void ModbusTcpTransport::onReadyRead()
{
    m_rx.append(m_socket->readAll());

    QByteArray frame;
    while (takeFrame(&frame)) {
        dispatchFrame(frame);
    }
}

void ModbusTcpTransport::dispatchFrame(const QByteArray &frame)
{
    const quint16 transaction = readU16(frame, 0);
    const quint8 unit = static_cast<quint8>(frame.at(kMbapHeaderSize));
    Q_UNUSED(unit);

    // 事务号匹配：读/写各一个槽位
    PendingKind kind = PendingKind::None;
    if (transaction != 0 && transaction == m_readTransaction) {
        kind = PendingKind::Read;
    } else if (transaction != 0 && transaction == m_writeTransaction) {
        kind = PendingKind::Write;
    }
    if (kind == PendingKind::None) {
        CBCT_LOG_DEBUG("device", "忽略不匹配的响应事务 {}", transaction);
        return;
    }

    const quint8 function = static_cast<quint8>(frame.at(kMbapHeaderSize + 1));

    if (function & 0x80) {
        // 异常响应：功能码最高位置 1，后跟异常码
        const int exceptionCode = (frame.size() > kMbapHeaderSize + 2)
                                      ? static_cast<quint8>(frame.at(kMbapHeaderSize + 2))
                                      : 0;
        CBCT_LOG_WARN("device", "Modbus 异常响应 fc={} code={}", function & 0x7F, exceptionCode);
        if (kind == PendingKind::Write) {
            m_writeOk = false;
            m_writeReady = true;
        } else {
            m_readResult.clear();
            m_readReady = false; // 读失败：不产生结果，交给上层超时计数
        }
        removePending(transaction);
        return;
    }

    if (kind == PendingKind::Read
        && (function == kFuncReadInputs || function == kFuncReadHolding)) {
        const int byteCount = (frame.size() > kMbapHeaderSize + 2)
                                  ? static_cast<quint8>(frame.at(kMbapHeaderSize + 2))
                                  : 0;
        const int available = frame.size() - (kMbapHeaderSize + 3);
        if (byteCount <= 0 || available < byteCount) {
            CBCT_LOG_WARN("device", "FC04 响应长度异常 byteCount={}", byteCount);
            removePending(transaction);
            return;
        }
        m_readResult.clear();
        m_readResult.reserve(byteCount / 2);
        const int base = kMbapHeaderSize + 3;
        for (int i = 0; i + 1 < byteCount; i += 2) {
            m_readResult.append(readU16(frame, base + i));
        }
        if (m_expectedCount > 0 && m_readResult.size() != m_expectedCount) {
            CBCT_LOG_WARN("device", "FC04 寄存器数不符 期望={} 实际={}", m_expectedCount,
                          m_readResult.size());
            m_readResult.clear();
            removePending(transaction);
            return;
        }
        m_readReady = true;
        removePending(transaction);
        return;
    }

    if (kind == PendingKind::Write && function == kFuncWriteRegisters) {
        m_writeOk = true;
        m_writeReady = true;
        removePending(transaction);
        return;
    }

    CBCT_LOG_DEBUG("device", "未预期的功能码 {}", function);
    removePending(transaction);
}

} // namespace cbct
