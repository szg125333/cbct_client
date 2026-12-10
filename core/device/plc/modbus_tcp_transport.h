/**
 * @file modbus_tcp_transport.h
 * @brief IPlcTransport 的 Modbus TCP 实现（异步，非阻塞）
 *
 * 支持功能码：
 * - FC04 Read Input Registers（读反馈块）
 * - FC16 Write Multiple Registers（写状态块 / 参数块）
 *
 * 一条连接上严格「一事务在飞」：begin* 返回 false 时本拍跳过，
 * 避免请求/响应串包（Modbus TCP 单连接的请求-响应语义）。
 */
#ifndef CBCT_MODBUS_TCP_TRANSPORT_H
#define CBCT_MODBUS_TCP_TRANSPORT_H

#include "device/plc/iplc_transport.h"

#include <QAbstractSocket>

class QTcpSocket;

namespace cbct {

class ModbusTcpTransport : public IPlcTransport
{
    Q_OBJECT

public:
    explicit ModbusTcpTransport(QObject *parent = nullptr);
    ~ModbusTcpTransport() override;

    void connectToHost(const QString &host, quint16 port) override;
    void disconnectFromHost() override;
    bool isConnected() const override;

    bool beginReadInputs(quint16 address, quint16 count) override;
    bool beginReadHolding(quint16 address, quint16 count) override;
    bool takeReadResult(QVector<quint16> *out) override;

    bool beginWriteRegisters(quint16 address, const QVector<quint16> &registers) override;
    bool takeWriteResult(bool *ok) override;

    bool busy() const override;
    int64_t pendingSinceMs() const override;
    void abortPending() override;

    /// 从站地址（默认 1）
    void setUnitId(quint16 unitId) { m_unitId = unitId; }
    /// 最近一次连接错误描述
    QString lastError() const { return m_lastError; }

private slots:
    void onReadyRead();
    void onSocketConnected();
    void onSocketDisconnected();
    void onSocketError(QAbstractSocket::SocketError error);

private:
    enum class PendingKind {
        None,
        Read,
        Write,
    };

    /// 组帧并发出；kind 记录事务类型。读写各允许一个在飞（互不阻塞）
    bool sendFrame(const QByteArray &pdu, PendingKind kind, quint16 expectedCount = 0);
    bool hasPending(PendingKind kind) const;
    quint16 transactionOf(PendingKind kind) const;
    void removePending(quint16 transaction);
    /// 从接收缓冲中切出一整帧；不足一帧返回 false
    bool takeFrame(QByteArray *frame);
    /// 处理收到的完整帧
    void dispatchFrame(const QByteArray &frame);
    void clearPending(const char *reason);

    QTcpSocket *m_socket = nullptr;
    QByteArray m_rx;                ///< 接收缓冲
    quint16 m_unitId = 1;
    quint16 m_nextTransaction = 1;
    // 读/写各一个在飞槽位：事务号用于匹配响应
    quint16 m_readTransaction = 0;
    quint16 m_writeTransaction = 0;
    int64_t m_readSinceMs = 0;
    int64_t m_writeSinceMs = 0;
    quint16 m_expectedCount = 0;

    QVector<quint16> m_readResult;
    bool m_readReady = false;
    bool m_writeOk = false;
    bool m_writeReady = false;
    QString m_lastError;
};

} // namespace cbct

#endif // CBCT_MODBUS_TCP_TRANSPORT_H
