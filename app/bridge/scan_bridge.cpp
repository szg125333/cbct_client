#include "bridge/scan_bridge.h"

#include "client_core.h"
#include "common/log_service.h"
#include "common/app_paths.h"
#include "device/analysis/frame_analyzer_stub.h"
#include "device/image/buffer_pool.h"
#include "device/image/image_dispatcher.h"
#include "device/image/projection_writer.h"
#include "device/plc/plc_client.h"
#include "recipe/recipe_json_codec.h"

#include <QJsonDocument>
#include <QMetaObject>
#include <QTimer>

namespace {

/// 从 recipe 推帧间隔（ms）；帧率非法时回退 25 ms
int frameIntervalMsFromRecipe(const cbct::Recipe &recipe)
{
    const int fps = recipe.detector.frameRateFps;
    if (fps <= 0) {
        return 25;
    }
    return qMax(1, 1000 / fps);
}

} // namespace

ScanBridge::ScanBridge(QObject *parent)
    : QObject(parent)
{
    cbct::PlcClient &plc = cbct::ClientCore::instance().plc();

    connect(&plc, &cbct::PlcClient::scanStateChanged, this, &ScanBridge::onPlcStateChanged);
    connect(&plc, &cbct::PlcClient::faultRaised, this, &ScanBridge::onPlcFault);

    connect(&plc, &cbct::PlcClient::applyParamsRequested,
            this, &ScanBridge::onApplyParamsRequested);
    connect(&plc, &cbct::PlcClient::diskCheckRequested,
            this, &ScanBridge::onDiskCheckRequested);
    connect(&plc, &cbct::PlcClient::manifestRequested, this, &ScanBridge::onManifestRequested);
    connect(&plc, &cbct::PlcClient::writerStartRequested, this,
            &ScanBridge::onWriterStartRequested);
    connect(&plc, &cbct::PlcClient::writerFinishRequested, this,
            &ScanBridge::onWriterFinishRequested);
    connect(&plc, &cbct::PlcClient::analyzerAbortRequested, this, [this]() {
        cbct::ClientCore::instance().writer().requestAbort(
            cbct::ClientCore::instance().plc().summary());
    });

    // 动作请求直接向上转发（由 MainWindow 接到具体模块）
    connect(&plc, &cbct::PlcClient::detectorStartRequested, this,
            &ScanBridge::detectorStartRequested);
    connect(&plc, &cbct::PlcClient::detectorStopRequested, this,
            &ScanBridge::detectorStopRequested);
    connect(&plc, &cbct::PlcClient::writerStartRequested, this, &ScanBridge::writerStartRequested);
    connect(&plc, &cbct::PlcClient::writerFinishRequested, this,
            &ScanBridge::writerFinishRequested);
    connect(&plc, &cbct::PlcClient::analyzerAbortRequested, this,
            &ScanBridge::analyzerAbortRequested);

    // 采集期间按 100 ms 刷新进度（角度由状态机实测值给出）
    m_progressTimer = new QTimer(this);
    m_progressTimer->setInterval(100);
    connect(m_progressTimer, &QTimer::timeout, this, [this]() { emit progressChanged(); });
}

cbct::plc::PlcParamBlock ScanBridge::buildParamBlock(const cbct::Recipe &recipe) const
{
    cbct::plc::PlcParamBlock block;
    block.targetAngleMilliDeg = static_cast<int32_t>(recipe.gantry.endAngleDeg * 1000.0);
    block.speedMilliDegS = static_cast<int32_t>(recipe.gantry.rotationSpeedDegS * 1000.0);
    block.kv = static_cast<uint16_t>(qBound(0.0, recipe.hvg.tubeVoltageKv, 65535.0));
    block.ma = static_cast<uint16_t>(qBound(0.0, recipe.hvg.tubeCurrentMa, 65535.0));
    block.exposureMs = static_cast<uint16_t>(qBound(0, recipe.hvg.exposureTimeMs, 65535));
    block.startAngleMilliDeg = static_cast<int32_t>(recipe.gantry.startAngleDeg * 1000.0);
    block.expectedFrames =
        static_cast<uint16_t>(qBound(1, recipe.gantry.totalFrames, 65535));
    block.crc16 = cbct::plc::computeParamCrc(block);
    return block;
}

cbct::ScanConfig ScanBridge::buildScanConfig(const cbct::Recipe &recipe) const
{
    cbct::ScanConfig config;
    config.startAngleDeg = recipe.gantry.startAngleDeg;
    config.endAngleDeg = recipe.gantry.endAngleDeg;
    config.expectedFrames = static_cast<uint32_t>(qMax(1, recipe.gantry.totalFrames));
    config.frameIntervalMs = frameIntervalMsFromRecipe(recipe);
    return config;
}

void ScanBridge::startScan(const cbct::Recipe &recipe)
{
    cbct::PlcClient &plc = cbct::ClientCore::instance().plc();
    cbct::ClientCore::instance().initialize();

    m_pendingParams = buildParamBlock(recipe);
    m_config = buildScanConfig(recipe);
    m_recipe = recipe;
    m_finishNotified = false;
    m_diskCheckReady = false;
    m_diskCheckOk = false;
    m_diskCheckStatus.clear();

    CBCT_LOG_INFO("bridge", "请求扫描 recipe={} 起止角={:.1f}~{:.1f} 帧数={} 间隔={}ms",
                  recipe.name.toStdString(), recipe.gantry.startAngleDeg,
                  recipe.gantry.endAngleDeg, recipe.gantry.totalFrames,
                  frameIntervalMsFromRecipe(recipe));

    // 落盘预检放在 armStart 之前同步做完：
    // 1) 保证状态机进入 Ready 前磁盘/带宽已经确认；
    // 2) 避免 ParamWriting 期间在 UI 线程做 256MB 写测试，阻塞
    //    detectorStartRequested 的派发，触发 0 帧看门狗。
    {
        cbct::WriteRequest request;
        request.expectedFrames = m_config.expectedFrames;
        request.startAngleDeg = m_config.startAngleDeg;
        request.endAngleDeg = m_config.endAngleDeg;
        request.frameIntervalMs = m_config.frameIntervalMs;
        request.width = cbct::ClientCore::instance().bufferPool().width();
        request.height = cbct::ClientCore::instance().bufferPool().height();
        const cbct::WritePreflightResult result =
            cbct::ProjectionWriter::preflight(cbct::paths::acquisitionRootDir(), request);
        m_diskCheckReady = true;
        m_diskCheckOk = result.ok;
        m_diskCheckStatus = result.message;
        CBCT_LOG_INFO("bridge", "落盘预检 ok={} {}（需求 {:.1f} MB/s，实测 {:.1f} MB/s）",
                      result.ok ? 1 : 0, result.message.toStdString(), result.requiredMbps,
                      result.measuredMbps);
    }

    // 参数/平板/预检结果必须先于 armStart 到达 plc-worker，否则 ParamWriting
    // 第一拍会拿默认全 0 参数写下去，造成一次无谓的重试。
    m_paramsPushed = true;
    QMetaObject::invokeMethod(&plc, "configureScan", Qt::QueuedConnection,
                              Q_ARG(cbct::ScanConfig, m_config));
    QMetaObject::invokeMethod(&plc, "applyParams", Qt::QueuedConnection,
                              Q_ARG(cbct::plc::PlcParamBlock, m_pendingParams));
    QMetaObject::invokeMethod(&plc, "reportModuleParams", Qt::QueuedConnection,
                              Q_ARG(int, static_cast<int>(cbct::ParamStage::Ok)),
                              Q_ARG(QString, QString()));
    QMetaObject::invokeMethod(&plc, "setDiskCheck", Qt::QueuedConnection, Q_ARG(bool, true),
                              Q_ARG(bool, m_diskCheckOk), Q_ARG(QString, m_diskCheckStatus));
    QMetaObject::invokeMethod(&plc, "armStart", Qt::QueuedConnection);
}

void ScanBridge::reportDetectorFailure(const QString &message)
{
    cbct::PlcClient &plc = cbct::ClientCore::instance().plc();
    CBCT_LOG_ERROR("bridge", "平板启动失败，请求快速停止：{}", message.toStdString());
    QMetaObject::invokeMethod(&plc, "requestStop", Qt::QueuedConnection, Q_ARG(int, 2),
                              Q_ARG(uint16_t, static_cast<uint16_t>(
                                                  cbct::ScanFaultCode::DetectorError)),
                              Q_ARG(QString, QStringLiteral("detector")));
}

void ScanBridge::stopScan()
{
    cbct::PlcClient &plc = cbct::ClientCore::instance().plc();
    CBCT_LOG_INFO("bridge", "操作员请求停止");
    QMetaObject::invokeMethod(&plc, "requestStop", Qt::QueuedConnection, Q_ARG(int, 1),
                              Q_ARG(uint16_t, 0), Q_ARG(QString, QStringLiteral("operator")));
}

void ScanBridge::resetFault()
{
    cbct::PlcClient &plc = cbct::ClientCore::instance().plc();
    QMetaObject::invokeMethod(&plc, "requestReset", Qt::QueuedConnection);
}

void ScanBridge::home()
{
    cbct::PlcClient &plc = cbct::ClientCore::instance().plc();
    QMetaObject::invokeMethod(&plc, "requestHome", Qt::QueuedConnection);
}

cbct::ScanState ScanBridge::state() const
{
    return cbct::ClientCore::instance().plc().scanState();
}

double ScanBridge::progressDeg() const
{
    return cbct::ClientCore::instance().plc().progressDeg();
}

cbct::ScanSummary ScanBridge::summary() const
{
    return cbct::ClientCore::instance().plc().summary();
}

uint16_t ScanBridge::faultCode() const
{
    return cbct::ClientCore::instance().plc().faultCode();
}

void ScanBridge::onPlcStateChanged(int state)
{
    const cbct::ScanState scanState = static_cast<cbct::ScanState>(state);
    CBCT_LOG_INFO("bridge", "扫描状态变为 {}", cbct::scanStateText(scanState).toStdString());
    emit stateChanged(state);

    if (scanState == cbct::ScanState::Acquiring) {
        m_progressTimer->start();
    } else {
        m_progressTimer->stop();
    }
    if (scanState == cbct::ScanState::Acquiring || scanState == cbct::ScanState::Stopping) {
        emit progressChanged();
    }

    if (scanState == cbct::ScanState::Idle && m_finishNotified == false) {
        // 收尾后回到空闲：若已有汇总则通知一次
        if (summary().valid) {
            m_finishNotified = true;
            emit scanFinished();
        }
    }
}

void ScanBridge::onPlcFault(int code, const QString &text)
{
    CBCT_LOG_ERROR("bridge", "扫描故障 {}：{}", code, text.toStdString());
    emit faultRaised(code, text);
}

void ScanBridge::onApplyParamsRequested()
{
    cbct::PlcClient &plc = cbct::ClientCore::instance().plc();

    // 状态机在「参数写入」期间每拍都会要求一次（幂等），这里只推一次真参数
    if (!m_paramsPushed) {
        m_paramsPushed = true;
        QMetaObject::invokeMethod(&plc, "applyParams", Qt::QueuedConnection,
                                  Q_ARG(cbct::plc::PlcParamBlock, m_pendingParams));

        // 平板参数（分辨率/帧率/binning）在探测器启动时生效，此处视为已确认
        QMetaObject::invokeMethod(&plc, "reportModuleParams", Qt::QueuedConnection,
                                  Q_ARG(int, static_cast<int>(cbct::ParamStage::Ok)),
                                  Q_ARG(QString, QString()));
    }
}

void ScanBridge::onDiskCheckRequested()
{
    cbct::PlcClient &plc = cbct::ClientCore::instance().plc();

    // startScan 已经同步做完预检；这里只需把结果再回执一次（状态机每拍可能重复请求）
    if (m_diskCheckReady) {
        QMetaObject::invokeMethod(&plc, "setDiskCheck", Qt::QueuedConnection,
                                  Q_ARG(bool, true), Q_ARG(bool, m_diskCheckOk),
                                  Q_ARG(QString, m_diskCheckStatus));
        return;
    }

    cbct::BufferPool &pool = cbct::ClientCore::instance().bufferPool();

    cbct::WriteRequest request;
    request.expectedFrames = m_config.expectedFrames;
    request.startAngleDeg = m_config.startAngleDeg;
    request.endAngleDeg = m_config.endAngleDeg;
    request.frameIntervalMs = m_config.frameIntervalMs;
    request.width = pool.width();
    request.height = pool.height();

    // 空间 + 写带宽基准测试（fail fast，别采到一半才发现写不动）
    const cbct::WritePreflightResult result =
        cbct::ProjectionWriter::preflight(cbct::paths::acquisitionRootDir(), request);

    CBCT_LOG_INFO("bridge", "落盘预检 ok={} {}（需求 {:.1f} MB/s，实测 {:.1f} MB/s）",
                  result.ok ? 1 : 0, result.message.toStdString(), result.requiredMbps,
                  result.measuredMbps);

    QMetaObject::invokeMethod(&plc, "setDiskCheck", Qt::QueuedConnection, Q_ARG(bool, true),
                              Q_ARG(bool, result.ok), Q_ARG(QString, result.message));
}

void ScanBridge::onWriterStartRequested()
{
    cbct::ClientCore::instance().imageDispatcher().setWriterEnabled(true);

    cbct::BufferPool &pool = cbct::ClientCore::instance().bufferPool();
    m_writeRequest = cbct::WriteRequest();
    m_writeRequest.recipeJson = QString::fromUtf8(
        QJsonDocument(cbct::RecipeJsonCodec::toJson(m_recipe)).toJson(QJsonDocument::Compact));
    m_writeRequest.expectedFrames = m_config.expectedFrames;
    m_writeRequest.startAngleDeg = m_config.startAngleDeg;
    m_writeRequest.endAngleDeg = m_config.endAngleDeg;
    m_writeRequest.frameIntervalMs = m_config.frameIntervalMs;
    m_writeRequest.width = pool.width();
    m_writeRequest.height = pool.height();

    QString error;
    if (!cbct::ClientCore::instance().writer().beginScan(cbct::paths::acquisitionRootDir(),
                                                         m_writeRequest, &error)) {
        CBCT_LOG_ERROR("bridge", "落盘启动失败：{}", error.toStdString());
        emit writerFailed(error);
        stopScan(); // 数据保不住就不要继续采
    }
}

void ScanBridge::onWriterFinishRequested()
{
    // 进入 Stopping 时 summary 还没填好（finishScan 尚未发生），
    // 真正的收尾推迟到 onManifestRequested()。
}

void ScanBridge::onManifestRequested()
{
    const cbct::ScanSummary s = summary();
    CBCT_LOG_INFO("bridge",
                  "扫描收尾 帧数={}/{} 掉帧={} 角度={:.2f}~{:.2f} 停止={} 故障={}",
                  s.framesReceived, s.framesExpected, s.droppedFrames, s.firstAngleDeg,
                  s.lastAngleDeg, cbct::stopKindName(s.stopKind), s.faultCode);

    // 此时 summary 已由 finishScan 填好，落盘线程可以写完整的 manifest
    cbct::ClientCore::instance().imageDispatcher().setWriterEnabled(false);
    cbct::ClientCore::instance().writer().requestFinish(
        s, cbct::ClientCore::instance().analyzer().lastResult());
}
