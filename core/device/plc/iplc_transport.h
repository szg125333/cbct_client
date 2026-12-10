/**
 * @file iplc_transport.h
 * @brief PLC 传输抽象：把「寄存器块怎么来」与「状态机怎么跑」解耦
 *
 * 存在意义：
 * - 生产实现是 Modbus TCP（云端模拟器）
 * - 测试实现可以是内存假数据（离线跑状态机，无需网络）
 * - 上下层只依赖本接口，替换不动业务代码
 *
 * 约定：所有操作**非阻塞**。超时由调用方（PlcClient）按 tick 判定。
 */
#ifndef CBCT_IPLC_TRANSPORT_H
#define CBCT_IPLC_TRANSPORT_H

#include <QObject>
#include <QString>
#include <QVector>

#include <cstdint>

namespace cbct {

class IPlcTransport : public QObject
{
    Q_OBJECT

public:
    explicit IPlcTransport(QObject *parent = nullptr)
        : QObject(parent)
    {
    }
    ~IPlcTransport() override = default;

    /// 建立连接（异步，成功后发 connected()）
    virtual void connectToHost(const QString &host, quint16 port) = 0;
    virtual void disconnectFromHost() = 0;
    virtual bool isConnected() const = 0;

    /**
     * @brief 发起一次「读输入区」
     * @return false 表示已有事务在飞（本拍跳过）
     */
    virtual bool beginReadInputs(quint16 address, quint16 count) = 0;

    /**
     * @brief 发起一次「读保持寄存器」（FC03，用于回读参数块做校验）
     * @return false 表示已有事务在飞
     */
    virtual bool beginReadHolding(quint16 address, quint16 count) = 0;

    /// 取走读结果；无结果返回 false
    virtual bool takeReadResult(QVector<quint16> *out) = 0;

    /**
     * @brief 发起一次「写保持寄存器」
     * @return false 表示已有事务在飞
     */
    virtual bool beginWriteRegisters(quint16 address, const QVector<quint16> &registers) = 0;

    /// 取走写结果（ok=false 表示异常响应或超时）
    virtual bool takeWriteResult(bool *ok) = 0;

    /// 是否有事务在飞（含刚发未回的）
    virtual bool busy() const = 0;

    /// 在飞事务的发起时刻（单调时钟 ms）；无事务返回 0
    virtual int64_t pendingSinceMs() const = 0;

    /// 放弃在飞事务（超时处理：断开重连由上层决定）
    virtual void abortPending() = 0;

signals:
    void connected();
    void disconnected(const QString &reason);
};

} // namespace cbct

#endif // CBCT_IPLC_TRANSPORT_H
