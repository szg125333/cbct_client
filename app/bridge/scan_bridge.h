/**
 * @file scan_bridge.h
 * @brief app ↔ core 扫描编排门面：UI 只通过本类控制扫描，不碰 plc-worker 线程细节
 *
 * 使用约定：本对象属于 UI 线程。
 */
#ifndef SCAN_BRIDGE_H
#define SCAN_BRIDGE_H

#include "device/image/projection_writer.h"
#include "device/plc/plc_blocks.h"
#include "device/scan/scan_sequencer.h"
#include "device/scan/scan_state.h"
#include "recipe/recipe_params.h"

#include <QObject>
#include <QString>

/**
 * @class ScanBridge
 * @brief 一次扫描的完整控制：下发参数 → 准备 → 采集 → 停止 → 收尾
 *
 * 状态与进度直接向 ClientCore::plc() 取（内部加锁拷贝），不缓存第二份状态。
 */
class ScanBridge : public QObject
{
    Q_OBJECT

public:
    explicit ScanBridge(QObject *parent = nullptr);

    /// 开始一次扫描：按配方配置状态机并请求开始
    void startScan(const cbct::Recipe &recipe);
    /// 操作员停止（有序停止）
    void stopScan();
    /// 清故障回空闲
    void resetFault();
    /// 回零
    void home();

    /// 最近一次下发的扫描配置（UI 用来显示期望帧数与角度跨度）
    const cbct::ScanConfig &config() const { return m_config; }

    /// 最近一次开始扫描使用的配方（DetectorBridge 启动平板用）
    const cbct::Recipe &recipe() const { return m_recipe; }

    /// 平板启动失败：以 DetectorError 快速停止，避免状态机空转在 Acquiring
    void reportDetectorFailure(const QString &message);

    cbct::ScanState state() const;
    double progressDeg() const;
    cbct::ScanSummary summary() const;
    uint16_t faultCode() const;

signals:
    void stateChanged(int state); ///< cbct::ScanState
    void faultRaised(int code, const QString &text);
    void progressChanged();
    void scanFinished(); ///< 收尾完成（状态回到空闲且已有汇总）
    void writerFailed(const QString &message); ///< 落盘启动失败（数据保不住）

    // 状态机请求的动作（由 MainWindow 接到具体模块）
    void detectorStartRequested();
    void detectorStopRequested();
    void writerStartRequested();
    void writerFinishRequested();
    void analyzerAbortRequested();

private slots:
    void onPlcStateChanged(int state);
    void onPlcFault(int code, const QString &text);
    void onApplyParamsRequested();
    void onDiskCheckRequested();
    void onManifestRequested();
    void onWriterStartRequested();
    void onWriterFinishRequested();

private:
    cbct::plc::PlcParamBlock buildParamBlock(const cbct::Recipe &recipe) const;
    cbct::ScanConfig buildScanConfig(const cbct::Recipe &recipe) const;

    cbct::plc::PlcParamBlock m_pendingParams; ///< 参数下发请求时回填
    cbct::ScanConfig m_config;                ///< 最近一次配置（缓存给 UI）
    cbct::Recipe m_recipe;                    ///< 最近一次配方（落盘 manifest 用）
    cbct::WriteRequest m_writeRequest;         ///< 落盘上下文
    bool m_finishNotified = false;
    bool m_paramsPushed = false;   ///< 一次扫描只推一次参数
    bool m_diskCheckReady = false; ///< 预检已在 startScan 中完成
    bool m_diskCheckOk = false;
    QString m_diskCheckStatus;     ///< 预检结果文案
    class QTimer *m_progressTimer = nullptr;
};

#endif // SCAN_BRIDGE_H
