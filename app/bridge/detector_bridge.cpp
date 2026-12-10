#include "bridge/detector_bridge.h"

#include "client_core.h"
#include "common/app_paths.h"
#include "common/log_service.h"
#include "device/detector_simulator.h"
#include "device/image/image_dispatcher.h"
#include "device/plc/plc_client.h"

#include <QMetaObject>

DetectorBridge::DetectorBridge(QObject *parent)
    : QObject(parent)
{
    auto &det = cbct::ClientCore::instance().detector();

    connect(&det, &cbct::DetectorSimulator::finished, this, [this]() {
        auto &d = cbct::ClientCore::instance().detector();
        m_produced = d.produced();
        emit productionFinished(d.produced());
    });

    connect(&det, &cbct::DetectorSimulator::errorOccurred, this,
            &DetectorBridge::acquisitionError);

    connect(&det, &cbct::DetectorSimulator::frameProduced, this,
            [this](quint32 seq) { m_produced = seq + 1; }, Qt::QueuedConnection);
}

bool DetectorBridge::startWithRecipe(const cbct::Recipe &recipe, QString *error)
{
    qRegisterMetaType<cbct::DetectorParams>("cbct::DetectorParams");
    qRegisterMetaType<cbct::DetectorRunParams>("cbct::DetectorRunParams");

    cbct::ClientCore::instance().initialize();
    auto &det = cbct::ClientCore::instance().detector();
    auto &dispatcher = cbct::ClientCore::instance().imageDispatcher();
    auto &pool = cbct::ClientCore::instance().bufferPool();

    dispatcher.resetForScan();
    pool.reopen();

    const QString dir = cbct::paths::simulatedProjectionDir();

    // 节拍：优先用 PLC 实测角速度 + 配方步长推导；拿不到再用配方帧率
    cbct::DetectorRunParams run;
    const int totalFrames = qMax(1, recipe.gantry.totalFrames);
    run.fallbackStartAngleDeg = recipe.gantry.startAngleDeg;
    run.fallbackStepDeg = (recipe.gantry.endAngleDeg - recipe.gantry.startAngleDeg)
                          / static_cast<double>(totalFrames);
    if (run.fallbackStepDeg <= 0.0) {
        run.fallbackStepDeg = 0.5;
    }
    run.maxFrames = static_cast<uint32_t>(totalFrames);

    // 节拍三级兜底：PLC 实测速度 → 配方角速度 → 配方帧率。
    // 进入 Acquiring 时 PLC 往往还没开始转（速度=0），必须用配方角速度才能与
    // 720/480/360 帧的触发步长对齐。
    const cbct::plc::PlcSnapshot snap = cbct::ClientCore::instance().plc().snapshot();
    double velocityDegPerSec = 0.0;
    if (snap.valid) {
        velocityDegPerSec = static_cast<double>(snap.status.velocityMilliDegS) / 1000.0;
    }
    if (velocityDegPerSec <= 0.001) {
        velocityDegPerSec = recipe.gantry.rotationSpeedDegS;
    }
    if (velocityDegPerSec > 0.001) {
        run.intervalMs = static_cast<int>(qBound(1.0, run.fallbackStepDeg / velocityDegPerSec * 1000.0,
                                                1000.0));
    } else if (recipe.detector.frameRateFps > 0) {
        run.intervalMs = qMax(1, 1000 / recipe.detector.frameRateFps);
    }

    CBCT_LOG_INFO("bridge", "请求平板出帧 recipe={} dir={} interval={}ms",
                  recipe.name.toStdString(), dir.toStdString(), run.intervalMs);

    bool ok = false;
    const bool invoked = QMetaObject::invokeMethod(
        &det, "beginAcquisition", Qt::BlockingQueuedConnection, Q_RETURN_ARG(bool, ok),
        Q_ARG(cbct::DetectorParams, recipe.detector), Q_ARG(QString, dir),
        Q_ARG(cbct::DetectorRunParams, run));

    if (!invoked) {
        if (error) {
            *error = QStringLiteral("无法调用平板线程 beginAcquisition");
        }
        return false;
    }
    if (!ok) {
        if (error) {
            *error = det.lastError();
        }
        CBCT_LOG_ERROR("bridge", "beginAcquisition 失败: {}", det.lastError().toStdString());
        return false;
    }

    m_produced = 0;
    emit started();
    return true;
}

void DetectorBridge::stop()
{
    auto &det = cbct::ClientCore::instance().detector();
    QMetaObject::invokeMethod(&det, "endAcquisition", Qt::QueuedConnection);
    emit stopped();
}

bool DetectorBridge::tryPopFrame(cbct::FrameRef &out)
{
    return cbct::ClientCore::instance().imageDispatcher().display()->tryPop(out);
}

int DetectorBridge::pendingFrames() const
{
    return cbct::ClientCore::instance().imageDispatcher().display()->size();
}

quint32 DetectorBridge::producedFrames() const
{
    return m_produced;
}
