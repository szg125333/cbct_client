#include "client_core.h"

#include "common/log_service.h"
#include "db/database_service.h"
#include "device/detector_simulator.h"
#include "device/analysis/frame_analyzer.h"
#include "device/analysis/frame_analyzer_stub.h"
#include "device/image/buffer_pool.h"
#include "device/image/image_dispatcher.h"
#include "device/image/projection_writer.h"
#include "device/plc/plc_client.h"
#include "ois/ois_service.h"
#include "recipe/recipe_manager.h"

namespace cbct {

ClientCore &ClientCore::instance()
{
    static ClientCore core;
    return core;
}

void ClientCore::initialize()
{
    if (m_initialized) {
        return;
    }
    CBCT_LOG_INFO("core", "ClientCore::initialize 开始");
    m_recipeManager->load();
    const bool dbOk = m_database->initialize();
    CBCT_LOG_INFO("core", "ClientCore::initialize 完成 db_ok={}", dbOk ? 1 : 0);
    m_initialized = true;
    emit ready();
}

void ClientCore::shutdown()
{
    if (m_shutdownDone) {
        return;
    }
    m_shutdownDone = true;
    CBCT_LOG_INFO("core", "ClientCore::shutdown 开始");

    // 1) 唤醒可能阻塞在队列/池上的采集与分发线程
    if (m_dispatcher) {
        m_dispatcher->stopDispatch();
    }
    if (m_pool) {
        m_pool->abort();
    }

    // 1.5) 停扫描编排 + PLC 线程（先停扫描，避免设备继续动）
    if (m_plc) {
        QMetaObject::invokeMethod(m_plc, "shutdown", Qt::QueuedConnection);
    }
    if (m_plcThread) {
        m_plcThread->quit();
        m_plcThread->wait(1500);
    }

    if (m_runner) {
        m_runner->requestInterruption();
        m_runner->wait(1500);
    }
    if (m_writer) {
        m_writer->requestInterruption();
        m_writer->wait(2000);
    }

    // 2) 停 detector 线程
    if (m_detectorThread) {
        m_detectorThread->quit();
        m_detectorThread->wait(1500);
    }

    // 3) 停 OIS 线程
    if (m_oisThread) {
        m_oisThread->quit();
        m_oisThread->wait(1500);
    }

    // 4) 停数据库线程
    if (m_database) {
        m_database->shutdown();
    }

    m_initialized = false;
    CBCT_LOG_INFO("core", "ClientCore::shutdown 完成");
}

RecipeManager &ClientCore::recipeManager()
{
    return *m_recipeManager;
}

DetectorSimulator &ClientCore::detector()
{
    return *m_detector;
}

BufferPool &ClientCore::bufferPool()
{
    return *m_pool;
}

ImageDispatcher &ClientCore::imageDispatcher()
{
    return *m_dispatcher;
}

DatabaseService &ClientCore::database()
{
    return *m_database;
}

FrameAnalyzerStub &ClientCore::analyzer()
{
    return *m_analyzer;
}

ProjectionWriter &ClientCore::writer()
{
    return *m_writer;
}

OisService &ClientCore::ois()
{
    return *m_ois;
}

PlcClient &ClientCore::plc()
{
    return *m_plc;
}

ClientCore::ClientCore(QObject *parent)
    : QObject(parent)
    , m_recipeManager(new RecipeManager(this))
    , m_pool(new BufferPool(32, 1440, 1440)) // ≥ Σ队列容量 + 并发消费者数
    , m_analyzer(new FrameAnalyzerStub())
    , m_writer(new ProjectionWriter())
    , m_dispatcher(new ImageDispatcher(2, 8, 8))
    , m_plcThread(new QThread(this))
    , m_detectorThread(new QThread(this))
    , m_oisThread(new QThread(this))
{
    // 跨线程投递的类型（Q_ARG / 队列信号）必须在任何 connect/emit 之前注册
    qRegisterMetaType<cbct::ScanConfig>("cbct::ScanConfig");
    qRegisterMetaType<cbct::ScanContext>("cbct::ScanContext");
    qRegisterMetaType<cbct::ResultRef>("cbct::ResultRef");
    qRegisterMetaType<cbct::DetectorParams>("cbct::DetectorParams");
    qRegisterMetaType<cbct::DetectorRunParams>("cbct::DetectorRunParams");
    qRegisterMetaType<cbct::plc::PlcParamBlock>("cbct::plc::PlcParamBlock");

    m_dispatcher->startDispatch();

    m_detector = new DetectorSimulator();
    m_detector->setFrameSink(m_dispatcher->input());
    m_detector->setBufferPool(m_pool);
    m_detector->setAngleLookup([](uint32_t seq, int32_t *milliDeg) {
        return ClientCore::instance().plc().angleForFrame(seq, milliDeg);
    });
    m_detector->moveToThread(m_detectorThread);
    m_detectorThread->setObjectName(QStringLiteral("detector-worker"));
    m_detectorThread->start();

    // PLC 客户端：扫描状态机 + Modbus 轮询都在 plc-worker 线程里
    m_plc = new PlcClient();
    m_plc->moveToThread(m_plcThread);
    m_plcThread->setObjectName(QStringLiteral("plc-worker"));
    m_plcThread->start();
    QMetaObject::invokeMethod(m_plc, "start", Qt::QueuedConnection);

    // 帧到达 → 帧看门狗与帧计数；平板报错 → 快速停止
    connect(
        m_detector, &DetectorSimulator::frameProduced, this,
        [this](quint32 seq) {
            QMetaObject::invokeMethod(m_plc, "notifyFrame", Qt::QueuedConnection);
            QMetaObject::invokeMethod(m_plc, "setFramesReceived", Qt::QueuedConnection,
                                      Q_ARG(quint32, seq + 1));
        },
        Qt::QueuedConnection);

    connect(
        m_detector, &DetectorSimulator::errorOccurred, this,
        [this](const QString &message) {
            CBCT_LOG_ERROR("core", "平板异常：{}", message.toStdString());
            QMetaObject::invokeMethod(m_plc, "requestStop", Qt::QueuedConnection, Q_ARG(int, 2),
                                      Q_ARG(uint16_t, 21),
                                      Q_ARG(QString, QStringLiteral("detector")));
        },
        Qt::QueuedConnection);

    // 排空判据交给分发器（三条下游队列是否都空）
    m_plc->setDrainProbe([this]() { return m_dispatcher->queuesDrained(); });

    // 在线分析：分析通道 → 分析线程 → 结果回写状态机
    m_dispatcher->setAnalysisEnabled(true);
    m_runner = new AnalyzerRunner(m_dispatcher->analysis(), m_analyzer, this);
    m_runner->start();
    connect(m_runner, &AnalyzerRunner::scanFinished, this, [this](const ResultRef &) {
        QMetaObject::invokeMethod(m_plc, "setAnalysisDone", Qt::QueuedConnection,
                                  Q_ARG(bool, true));
    });
    connect(m_plc, &PlcClient::detectorStartRequested, this, [this]() {
        static std::atomic<uint32_t> scanId{0};
        const ScanConfig cfg = m_plc->scanConfig();
        ScanContext context;
        context.scanId = ++scanId;
        context.expectedFrames = cfg.expectedFrames;
        context.startAngleDeg = cfg.startAngleDeg;
        context.endAngleDeg = cfg.endAngleDeg;
        m_runner->beginScan(context);
    });
    connect(m_plc, &PlcClient::detectorStopRequested, this,
            [this]() { m_runner->requestFinish(); });

    // 实时落盘：写通道 → 落盘线程（缺帧即数据作废，所以用 Block 策略）
    m_writer->setChannel(m_dispatcher->writer());
    m_writer->setAngleProvider([](uint32_t seq, int32_t *milliDeg) {
        return ClientCore::instance().plc().angleForFrame(seq, milliDeg);
    });
    m_writer->setAnalysisProvider([this]() { return m_analyzer->lastResult(); });
    m_writer->start();
    connect(m_writer, &ProjectionWriter::scanFinished, this,
            [this](bool ok, const QString &message) {
                CBCT_LOG_INFO("core", "落盘收尾 ok={} {}", ok ? 1 : 0, message.toStdString());
            });

    m_database = new DatabaseService(this);

    m_ois = new OisService();
    m_ois->moveToThread(m_oisThread);
    m_oisThread->setObjectName(QStringLiteral("ois-worker"));
    m_oisThread->start();
}

ClientCore::~ClientCore()
{
    shutdown();

    if (m_detectorThread) {
        m_detectorThread->quit();
        m_detectorThread->wait(500);
    }
    if (m_oisThread) {
        m_oisThread->quit();
        m_oisThread->wait(500);
    }
    if (m_plcThread) {
        m_plcThread->quit();
        m_plcThread->wait(500);
    }
    delete m_writer;
    m_writer = nullptr;
    delete m_runner;
    m_runner = nullptr;
    delete m_analyzer;
    m_analyzer = nullptr;
    delete m_dispatcher;
    m_dispatcher = nullptr;
    delete m_pool;
    m_pool = nullptr;
}

} // namespace cbct
