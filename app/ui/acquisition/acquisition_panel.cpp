#include "acquisition_panel.h"
#include "ui_acquisition_panel.h"

#include "bridge/detector_bridge.h"
#include "bridge/ois_bridge.h"
#include "bridge/record_bridge.h"
#include "bridge/recipe_bridge.h"
#include "bridge/scan_bridge.h"
#include "client_core.h"
#include "common/app_paths.h"
#include "common/log_service.h"
#include "db/database_service.h"
#include "recipe/recipe_manager.h"
#include "recipe_dialog.h" // ui/acquisition/

#include <QAbstractItemView>
#include <QDateTime>
#include <QDebug>
#include <QHeaderView>
#include <QMainWindow>
#include <QTableWidgetItem>

namespace {
const char kAddRecipeMagic[] = "__add__";
}

AcquisitionPanel::AcquisitionPanel(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::AcquisitionPanel)
    , m_recipeBridge(new RecipeBridge(this))
    , m_detectorBridge(new DetectorBridge(this))
    , m_scanBridge(new ScanBridge(this))
    , m_recordBridge(new RecordBridge(this))
    , m_oisBridge(new OisBridge(this))
{
    ui->setupUi(this);

    setupRecipeCombo();
    setupRecordsTable();

    ui->lbDeviceStatus->setText(tr("设备状态：就绪（模拟）"));

    // ---- 先连信号，再 initialize（避免初始化失败时错过 dbError）----
    connect(m_recordBridge, &RecordBridge::recordsUpdated,
            this, &AcquisitionPanel::fillRecordsTable);
    connect(m_recordBridge, &RecordBridge::databaseError,
            this, &AcquisitionPanel::showDatabaseError);

    connect(ui->cbRecipe,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            &AcquisitionPanel::onRecipeIndexChanged);

    connect(m_recipeBridge, &RecipeBridge::recipesUpdated,
            this, &AcquisitionPanel::setupRecipeCombo);

    connect(ui->btnStart, &QPushButton::clicked,
            this, &AcquisitionPanel::onStartClicked);

    // ---- 扫描状态机 → 设备状态显示；收尾 → 写库刷表 ----
    connect(m_scanBridge, &ScanBridge::stateChanged,
            this, &AcquisitionPanel::onScanStateChanged);
    connect(m_scanBridge, &ScanBridge::scanFinished,
            this, &AcquisitionPanel::onScanFinished);
    connect(m_scanBridge, &ScanBridge::faultRaised,
            this, &AcquisitionPanel::onScanFault);

    // ---- 状态机动作 → 平板启停（此前缺失，Acquiring 时无人启动平板）----
    connect(m_scanBridge, &ScanBridge::detectorStartRequested, this, [this]() {
        QString error;
        if (!m_detectorBridge->startWithRecipe(m_scanBridge->recipe(), &error)) {
            m_scanBridge->reportDetectorFailure(error);
        }
    });
    connect(m_scanBridge, &ScanBridge::detectorStopRequested,
            m_detectorBridge, &DetectorBridge::stop);

    // ---- 平板异常也单独提示（由状态机转成故障）----
    connect(m_detectorBridge, &DetectorBridge::acquisitionError,
            this, [this](const QString &err) {
                ui->lbDeviceStatus->setText(tr("设备状态：平板异常 - %1").arg(err));
            });

    // ClientCore::initialize 会打开 SQLite；失败经 databaseError 提示
    cbct::ClientCore::instance().initialize();
    CBCT_LOG_INFO("ui", "采集页初始化 db_ready={}",
                  cbct::ClientCore::instance().database().isReady() ? 1 : 0);
    checkDatabaseOnStartup();

    // 启动加载历史检测记录（与采集结束后的加载共用 fillRecordsTable）
    if (cbct::ClientCore::instance().database().isReady()) {
        m_recordBridge->reloadRecent(100);
    }

    // ---- OIS 下载 ----
    connect(ui->btnDownload, &QPushButton::clicked,
            this, &AcquisitionPanel::onDownloadClicked);
    connect(m_oisBridge, &OisBridge::statusText, this, [this](const QString &t) {
        ui->lbOisStatus->setText(tr("OIS：%1").arg(t));
    });
    connect(m_oisBridge, &OisBridge::failed,
            this, &AcquisitionPanel::onOisFailed);
    connect(m_oisBridge, &OisBridge::studiesReady,
            this, &AcquisitionPanel::onOisStudiesReady);
    connect(m_oisBridge, &OisBridge::downloadDone,
            this, &AcquisitionPanel::onOisDownloadDone);
    connect(m_oisBridge, &OisBridge::downloadProgress,
            this, &AcquisitionPanel::onOisProgress);
}

AcquisitionPanel::~AcquisitionPanel()
{
    delete ui;
}

void AcquisitionPanel::onRecipeIndexChanged(int index)
{
    if (index < 0) {
        return;
    }
    if (ui->cbRecipe->itemData(index).toString() == QLatin1String(kAddRecipeMagic)) {
        const int previous = qMax(0, index - 1);
        ui->cbRecipe->blockSignals(true);
        ui->cbRecipe->setCurrentIndex(previous);
        ui->cbRecipe->blockSignals(false);

        RecipeDialog dialog(this);
        if (dialog.exec() == QDialog::Accepted) {
            QString error;
            if (m_recipeBridge->addRecipe(dialog.recipe(), &error)) {
                m_recipeBridge->refresh();
            } else {
                ui->lbRecipeSummary->setText(error);
            }
        }
        updateSummaryFromSelection();
        return;
    }

    updateSummaryFromSelection();
}

void AcquisitionPanel::onStartClicked()
{
    CBCT_LOG_INFO("ui", "用户点击开始采集");
    cbct::Recipe recipe;
    if (!currentRecipe(recipe)) {
        CBCT_LOG_WARN("ui", "未选择有效配方");
        m_currentRecipeId.clear();
        m_currentRecipeName = tr("（未选择）");
        persistAndRefresh(makeRecord(tr("失败"), tr("请选择有效配方"), 0));
        return;
    }
    m_currentRecipeId = recipe.id;
    m_currentRecipeName = recipe.name;

    m_lastFrames = 0;
    m_scanRecordWritten = false;

    // 交给扫描状态机：Preparing（下发参数 + 预检）→ Ready → Acquiring
    m_scanBridge->startScan(recipe);
    ui->btnStart->setEnabled(false);
    ui->lbDeviceStatus->setText(tr("设备状态：准备中"));
}

void AcquisitionPanel::onStopClicked()
{
    stopAcquisition();
}

void AcquisitionPanel::stopAcquisition()
{
    CBCT_LOG_INFO("ui", "用户停止采集");
    m_scanBridge->stopScan();
}

void AcquisitionPanel::updateSummaryFromSelection()
{
    const int index = ui->cbRecipe->currentIndex();
    if (index < 0) {
        ui->lbRecipeSummary->setText(tr("参数：kV: --    mA: --    时间: --"));
        return;
    }
    if (ui->cbRecipe->itemData(index).toString() == QLatin1String(kAddRecipeMagic)) {
        return;
    }
    const QString id = ui->cbRecipe->itemData(index).toString();
    m_currentRecipeId = id;
    const cbct::Recipe r = cbct::ClientCore::instance().recipeManager().findById(id);
    m_currentRecipeName = r.name;
    ui->lbRecipeSummary->setText(m_recipeBridge->summaryOf(id));
}

void AcquisitionPanel::setupRecipeCombo()
{
    const QString previousId = ui->cbRecipe->currentData().toString();

    ui->cbRecipe->blockSignals(true);
    ui->cbRecipe->clear();

    const QStringList recipeNames = m_recipeBridge->names();
    for (int i = 0; i < recipeNames.size(); ++i) {
        ui->cbRecipe->addItem(recipeNames.at(i), m_recipeBridge->idAt(i));
    }

    ui->cbRecipe->insertSeparator(ui->cbRecipe->count());
    ui->cbRecipe->addItem(QStringLiteral("＋ 新增配方…"), QLatin1String(kAddRecipeMagic));

    int select = 0;
    if (!previousId.isEmpty()) {
        const int idx = ui->cbRecipe->findData(previousId);
        if (idx >= 0) {
            select = idx;
        }
    }
    ui->cbRecipe->setCurrentIndex(select);
    ui->cbRecipe->blockSignals(false);

    updateSummaryFromSelection();
}

void AcquisitionPanel::setupRecordsTable()
{
    auto *table = ui->tableRecords;
    table->setColumnCount(5);
    table->setHorizontalHeaderLabels({
        tr("时间"),
        tr("配方"),
        tr("状态"),
        tr("帧数"),
        tr("备注"),
    });
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table->setAlternatingRowColors(true);
    table->clearContents();
    table->setRowCount(0);
}

void AcquisitionPanel::showDatabaseError(const QString &message)
{
    CBCT_LOG_ERROR("ui", "界面收到数据库错误: {}", message.toStdString());
    ui->lbDeviceStatus->setText(tr("设备状态：数据库错误"));
    ui->lbRecipeSummary->setText(tr("数据库错误：%1").arg(message));
    qWarning().noquote() << QStringLiteral("[AcquisitionPanel] 数据库错误: %1").arg(message);
}

void AcquisitionPanel::checkDatabaseOnStartup()
{
    auto &db = cbct::ClientCore::instance().database();
    if (db.isReady()) {
        return;
    }
    const QString path = cbct::paths::databaseFilePath();
    showDatabaseError(
        tr("初始化失败，无法读取历史记录。请检查文件可写：%1").arg(path));
}

void AcquisitionPanel::fillRecordsTable(const QList<cbct::DetectionRecord> &list)
{
    auto *table = ui->tableRecords;
    table->setRowCount(0);
    for (const cbct::DetectionRecord &r : list) {
        const int row = table->rowCount();
        table->insertRow(row);
        const QString timeText = r.finishedAt.isValid()
            ? r.finishedAt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
            : QStringLiteral("—");
        table->setItem(row, 0, new QTableWidgetItem(timeText));
        table->setItem(row, 1, new QTableWidgetItem(r.recipeName));
        table->setItem(row, 2, new QTableWidgetItem(r.status));
        table->setItem(row, 3, new QTableWidgetItem(QString::number(r.frameCount)));
        table->setItem(row, 4, new QTableWidgetItem(r.note));
    }
    table->scrollToBottom();
}

cbct::DetectionRecord AcquisitionPanel::makeRecord(const QString &status,
                                                   const QString &note,
                                                   int frames) const
{
    cbct::DetectionRecord rec;
    rec.recipeId = m_currentRecipeId;
    rec.recipeName = m_currentRecipeName;
    rec.status = status;
    rec.note = note;
    rec.frameCount = frames;
    rec.finishedAt = QDateTime::currentDateTime();
    return rec;
}

void AcquisitionPanel::persistAndRefresh(const cbct::DetectionRecord &record)
{
    CBCT_LOG_INFO("ui", "写入检测记录 recipe={} status={} frames={}",
                  record.recipeName.toStdString(),
                  record.status.toStdString(),
                  record.frameCount);
    // 1) 异步 INSERT（db 线程）
    m_recordBridge->appendRecord(record);
    // 2) 再 query 最近列表刷表（DB 队列保证 INSERT 先于 SELECT）
    m_recordBridge->reloadRecent(100);
}

bool AcquisitionPanel::currentRecipe(cbct::Recipe &out) const
{
    const int index = ui->cbRecipe->currentIndex();
    if (index < 0) {
        return false;
    }
    const QVariant data = ui->cbRecipe->itemData(index);
    if (!data.isValid() || data.toString() == QLatin1String(kAddRecipeMagic)) {
        return false;
    }
    const QString id = data.toString();
    out = cbct::ClientCore::instance().recipeManager().findById(id);
    return !out.id.isEmpty();
}

void AcquisitionPanel::onDownloadClicked()
{
    CBCT_LOG_INFO("ui", "用户点击从 OIS 下载");
    ui->btnDownload->setEnabled(false);
    ui->lbOisStatus->setText(tr("OIS：正在连接服务器…"));
    m_downloadPending = true;
    m_oisStudies.clear();
    m_oisSeries.clear();
    m_oisBridge->fetchStudies();
}

void AcquisitionPanel::onOisStudiesReady(const QList<cbct::OisStudy> &studies)
{
    m_oisStudies = studies;
    if (studies.isEmpty()) {
        onOisFailed(tr("服务器未返回检查列表"));
        return;
    }

    // 取第一条检查填患者信息（模拟服务器多为演示数据）
    const cbct::OisStudy &st = studies.first();
    ui->lePatientName->setText(st.patientName);
    ui->lePatientId->setText(st.studyId);
    ui->leStudyId->setText(st.studyId);

    m_downloadPatientId = st.studyId;   // 演示协议：用 study_id 作为 patient_id 路径段
    m_downloadStudyUid = st.studyId;
    m_downloadSeriesUid = QStringLiteral("SER001");

    ui->lbOisStatus->setText(tr("OIS：已取检查，准备下载序列 %1…").arg(m_downloadSeriesUid));
    m_oisBridge->download(m_downloadPatientId, m_downloadStudyUid, m_downloadSeriesUid);
}

void AcquisitionPanel::onOisProgress(int framesDone, int framesTotal, qint64 bytes)
{
    Q_UNUSED(bytes)
    if (framesTotal > 0) {
        ui->lbOisStatus->setText(
            tr("OIS：下载中 %1/%2 帧").arg(framesDone).arg(framesTotal));
    } else {
        ui->lbOisStatus->setText(tr("OIS：下载中 %1 帧").arg(framesDone));
    }
}

void AcquisitionPanel::onOisDownloadDone(const cbct::OisDownloadResult &result)
{
    m_downloadPending = false;
    ui->btnDownload->setEnabled(true);
    ui->lbOisStatus->setText(
        tr("OIS：完成，%1 帧 → %2").arg(result.fileCount).arg(result.localDir));
    CBCT_LOG_INFO("ui", "OIS 下载完成 dir={}", result.localDir.toStdString());
}

void AcquisitionPanel::onOisFailed(const QString &message)
{
    m_downloadPending = false;
    ui->btnDownload->setEnabled(true);
    ui->lbOisStatus->setText(tr("OIS：失败 %1").arg(message));
    CBCT_LOG_ERROR("ui", "OIS 失败: {}", message.toStdString());
}

void AcquisitionPanel::onScanStateChanged(int state)
{
    const auto scanState = static_cast<cbct::ScanState>(state);
    ui->lbDeviceStatus->setText(tr("设备状态：%1").arg(cbct::scanStateText(scanState)));

    switch (scanState) {
    case cbct::ScanState::Acquiring:
        ui->btnStart->setEnabled(false);
        emit acquisitionStarted(); // 切到 2D 页并开始拉帧
        break;
    case cbct::ScanState::Idle:
        ui->btnStart->setEnabled(true);
        break;
    case cbct::ScanState::Fault:
    case cbct::ScanState::Stopping:
        ui->btnStart->setEnabled(false);
        break;
    default:
        break;
    }

    // 收尾一次就落一条检测记录（Fault / Finished / 回到 Idle 均可触发）
    const bool terminal = (scanState == cbct::ScanState::Fault
                           || scanState == cbct::ScanState::Idle);
    if (terminal && !m_scanRecordWritten) {
        const cbct::ScanSummary summary = m_scanBridge->summary();
        if (summary.valid) {
            m_scanRecordWritten = true;
            m_lastFrames = static_cast<int>(summary.framesReceived);
            const bool ok = (summary.faultCode == 0);
            const QString note =
                tr("帧 %1/%2，掉帧 %3，角度 %4°~%5°%6")
                    .arg(summary.framesReceived)
                    .arg(summary.framesExpected)
                    .arg(summary.droppedFrames)
                    .arg(summary.firstAngleDeg, 0, 'f', 1)
                    .arg(summary.lastAngleDeg, 0, 'f', 1)
                    .arg(ok ? QString()
                            : QStringLiteral("，故障 %1").arg(cbct::scanFaultText(summary.faultCode)));
            persistAndRefresh(makeRecord(ok ? tr("成功") : tr("失败"), note, m_lastFrames));
            emit acquisitionFinished(m_lastFrames, m_currentRecipeName);
        }
    }
}

void AcquisitionPanel::onScanFinished()
{
    ui->lbDeviceStatus->setText(tr("设备状态：空闲"));
    ui->btnStart->setEnabled(true);
}

void AcquisitionPanel::onScanFault(int code, const QString &text)
{
    CBCT_LOG_ERROR("ui", "扫描故障 {}：{}", code, text.toStdString());
    ui->lbDeviceStatus->setText(tr("设备状态：故障 - %1").arg(text));
}
