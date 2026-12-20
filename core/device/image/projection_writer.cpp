#include "device/image/projection_writer.h"

#include "common/log_service.h"
#include "device/image/scan_output_dir.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <QStorageInfo>

#include <algorithm>
#include <vector>

#if defined(Q_OS_UNIX)
#include <unistd.h>
#endif

namespace cbct {

namespace {

constexpr int kHeaderSize = 100;
constexpr int kFsyncEveryFrames = 256;
// 写带宽基准：单次测量在虚拟盘/共享盘上抖动很大（同一 256MB 可能测出 110~250 MB/s），
// 改为预热一次 + 多轮取样取中位数，避免偶发低值误判落盘不可用。
constexpr qint64 kBandwidthWarmupBytes = 16LL * 1024 * 1024;   // 16 MB 预热
constexpr qint64 kBandwidthRoundBytes = 64LL * 1024 * 1024;    // 每轮 64 MB
constexpr int kBandwidthRounds = 3;                            // 三轮取中位数
constexpr int kBandwidthChunkBytes = 4 * 1024 * 1024;
// 安全系数：实际扫描写队列有缓冲，实测持续写入略低于需求也能不丢帧完成。
constexpr double kBandwidthSafetyFactor = 1.1;

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

/// .his 头字段是**小端 u16/u32**（与 catphan 数据、HisProjectionSequence 一致）
void putU16(QByteArray &out, int offset, quint16 value)
{
    if (out.size() < offset + 2) {
        out.resize(offset + 2);
    }
    out[offset] = static_cast<char>(value & 0xFF);
    out[offset + 1] = static_cast<char>((value >> 8) & 0xFF);
}

void putU32(QByteArray &out, int offset, quint32 value)
{
    if (out.size() < offset + 4) {
        out.resize(offset + 4);
    }
    out[offset] = static_cast<char>(value & 0xFF);
    out[offset + 1] = static_cast<char>((value >> 8) & 0xFF);
    out[offset + 2] = static_cast<char>((value >> 16) & 0xFF);
    out[offset + 3] = static_cast<char>((value >> 24) & 0xFF);
}

QByteArray makeHisHeader(int width, int height)
{
    QByteArray header(kHeaderSize, '\0');
    const quint32 fileSize =
        static_cast<quint32>(kHeaderSize + static_cast<qint64>(width) * height * 2);
    putU32(header, 0, fileSize);
    putU16(header, 4, static_cast<quint16>(kHeaderSize));
    putU16(header, 10, 16); // bit depth
    putU16(header, 16, static_cast<quint16>(width));
    putU16(header, 18, static_cast<quint16>(height));
    return header;
}

} // namespace

ProjectionWriter::ProjectionWriter(QObject *parent)
    : QThread(parent)
{
}

ProjectionWriter::~ProjectionWriter()
{
    requestInterruption();
    if (m_channel) {
        m_channel->abort();
    }
    wait(2000);
}

WritePreflightResult ProjectionWriter::preflight(const QString &rootDir,
                                                 const WriteRequest &request)
{
    WritePreflightResult result;
    if (request.width <= 0 || request.height <= 0 || request.expectedFrames == 0) {
        result.message = QStringLiteral("扫描参数不完整，无法预检");
        return result;
    }

    const qint64 frameBytes = static_cast<qint64>(request.width) * request.height * 2 + kHeaderSize;
    result.requiredBytes = frameBytes * static_cast<qint64>(request.expectedFrames);
    const double frameIntervalSec = qMax(1, request.frameIntervalMs) / 1000.0;
    result.requiredMbps =
        (static_cast<double>(frameBytes) / (1024.0 * 1024.0)) / frameIntervalSec;

    // 根目录可能尚未创建（首次采集）；预检本身要往里写探测文件，先建目录。
    if (!QDir().mkpath(rootDir)) {
        result.message = QStringLiteral("无法创建落盘根目录：%1").arg(rootDir);
        return result;
    }

    // 1) 空间：所需 × 1.2
    const QStorageInfo storage(rootDir);
    if (storage.isValid() && storage.bytesAvailable() >= 0) {
        const qint64 need = static_cast<qint64>(result.requiredBytes * 1.2);
        if (storage.bytesAvailable() < need) {
            result.message = QStringLiteral("磁盘空间不足：需要 %1 GB，可用 %2 GB")
                                 .arg(need / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2)
                                 .arg(storage.bytesAvailable() / (1024.0 * 1024.0 * 1024.0), 0, 'f',
                                      2);
            return result;
        }
    }

    // 2) 写带宽基准：顺序写 256 MB 测实际速度
    const QString probePath =
        rootDir + QStringLiteral("/.bw_probe_") + QString::number(nowMs()) + QStringLiteral(".bin");
    QFile probe(probePath);
    if (!probe.open(QIODevice::WriteOnly)) {
        result.message = QStringLiteral("无法写入落盘目录：%1").arg(rootDir);
        return result;
    }

    const std::vector<char> chunk(kBandwidthChunkBytes, 'A');

    // 顺序写 bytes 字节并 fsync，返回 MB/s；失败返回 false
    auto measureWrite = [&](qint64 bytes, double *mbps) -> bool {
        if (!probe.resize(0) || !probe.seek(0)) {
            return false;
        }
        QElapsedTimer timer;
        timer.start();
        qint64 written = 0;
        while (written < bytes) {
            const qint64 remain = bytes - written;
            const qint64 toWrite = qMin<qint64>(static_cast<qint64>(chunk.size()), remain);
            const qint64 n = probe.write(chunk.data(), toWrite);
            if (n <= 0) {
                return false;
            }
            written += n;
        }
        if (!probe.flush()) {
            return false;
        }
#if defined(Q_OS_UNIX)
        if (::fsync(probe.handle()) != 0) {
            return false;
        }
#endif
        const double seconds = qMax(0.001, timer.elapsed() / 1000.0);
        *mbps = (static_cast<double>(bytes) / (1024.0 * 1024.0)) / seconds;
        return true;
    };

    bool writeOk = true;
    double warmupMbps = 0.0;
    if (!measureWrite(kBandwidthWarmupBytes, &warmupMbps)) {
        writeOk = false;
    }

    QVector<double> samples;
    for (int i = 0; writeOk && i < kBandwidthRounds; ++i) {
        double mbps = 0.0;
        if (!measureWrite(kBandwidthRoundBytes, &mbps)) {
            writeOk = false;
            break;
        }
        samples.append(mbps);
    }
    probe.close();
    QFile::remove(probePath);

    if (!writeOk || samples.isEmpty()) {
        result.message = QStringLiteral("落盘目录写入失败（只读或权限不足）");
        return result;
    }

    std::sort(samples.begin(), samples.end());
    result.measuredMbps = samples.at(samples.size() / 2); // 中位数

    const double minRequiredMbps = result.requiredMbps * kBandwidthSafetyFactor;
    if (result.measuredMbps < minRequiredMbps) {
        result.message =
            QStringLiteral("写带宽不足：实测 %1 MB/s，需要 ≥ %2 MB/s（需求 %3 × %4）")
                .arg(result.measuredMbps, 0, 'f', 0)
                .arg(minRequiredMbps, 0, 'f', 0)
                .arg(result.requiredMbps, 0, 'f', 0)
                .arg(kBandwidthSafetyFactor, 0, 'f', 1);
        return result;
    }

    result.ok = true;
    result.message = QStringLiteral("空间与写带宽满足（实测 %1 MB/s，需求 %2 MB/s）")
                         .arg(result.measuredMbps, 0, 'f', 0)
                         .arg(result.requiredMbps, 0, 'f', 0);
    return result;
}

bool ProjectionWriter::beginScan(const QString &rootDir, const WriteRequest &request,
                                QString *error)
{
    QString dirError;
    const QString dir = scanout::makeScanDir(rootDir, QString(), &dirError);
    if (dir.isEmpty()) {
        if (error) {
            *error = dirError;
        }
        return false;
    }

    {
        QMutexLocker locker(&m_stateMutex);
        m_rootDir = rootDir;
        m_outputDir = dir;
        m_request = request;
        m_beginPending = true;
        m_active = true;
        m_finishRequested = false;
        m_abortRequested = false;
        m_summary = ScanSummary();
        m_analysis.reset();
        m_frameTimestamps.clear();
        m_frameAnglesMilliDeg.clear();
    }
    m_written = 0;

    CBCT_LOG_INFO("device", "落盘开始 dir={} 计划帧={} 单帧={}KB", dir.toStdString(),
                  request.expectedFrames,
                  (static_cast<qint64>(request.width) * request.height * 2) / 1024);
    return true;
}

void ProjectionWriter::requestFinish(const ScanSummary &summary, const ResultRef &analysis)
{
    QMutexLocker locker(&m_stateMutex);
    m_summary = summary;
    m_analysis = analysis;
    m_finishRequested = true;
}

void ProjectionWriter::requestAbort(const ScanSummary &summary)
{
    QMutexLocker locker(&m_stateMutex);
    m_summary = summary;
    m_abortRequested = true;
    m_finishRequested = true;
}

QString ProjectionWriter::outputDir() const
{
    QMutexLocker locker(&m_stateMutex);
    return m_outputDir;
}

bool ProjectionWriter::writeOneFrame(const FrameRef &frame, QString *error)
{
    if (!frame || !frame->buffer) {
        if (error) {
            *error = QStringLiteral("空帧");
        }
        return false;
    }

    QString dir;
    {
        QMutexLocker locker(&m_stateMutex);
        dir = m_outputDir;
    }
    if (dir.isEmpty()) {
        if (error) {
            *error = QStringLiteral("落盘目录未初始化");
        }
        return false;
    }

    const int width = frame->width();
    const int height = frame->height();
    const QString path = dir + QStringLiteral("/image_rawA_%1.his")
                                   .arg(frame->seq, 5, 10, QLatin1Char('0'));

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = QStringLiteral("无法创建帧文件：%1").arg(path);
        }
        return false;
    }

    const QByteArray header = makeHisHeader(width, height);
    if (file.write(header) != header.size()) {
        if (error) {
            *error = QStringLiteral("写帧头失败：%1").arg(path);
        }
        return false;
    }

    const std::size_t pixelCount =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    const qint64 bytes =
        static_cast<qint64>(pixelCount * sizeof(uint16_t));
    const qint64 wrote = file.write(reinterpret_cast<const char *>(frame->buffer->pixels.data()),
                                   bytes);
    if (wrote != bytes) {
        if (error) {
            *error = QStringLiteral("写像素失败（磁盘满？）：%1").arg(path);
        }
        return false;
    }

    // 缓冲写 + 定时 fsync（不每帧刷，否则吃掉帧预算）
    const quint32 index = m_written.load();
    if ((index + 1) % kFsyncEveryFrames == 0) {
#if defined(Q_OS_UNIX)
        ::fsync(file.handle());
#endif
        CBCT_LOG_DEBUG("device", "落盘 fsync @{} 帧", index + 1);
    }
    file.close();

    {
        QMutexLocker locker(&m_stateMutex);
        m_frameTimestamps.append(frame->timestampMs);
        int32_t angleMilli = static_cast<int32_t>(frame->angleDeg * 1000.0);
        if (m_angleProvider) {
            int32_t measured = 0;
            if (m_angleProvider(frame->seq, &measured)) {
                angleMilli = measured;
            }
        }
        m_frameAnglesMilliDeg.append(angleMilli);
    }

    ++m_written;
    return true;
}

bool ProjectionWriter::writeManifest(const QString &status, const QString &note, QString *error)
{
    QString dir;
    WriteRequest request;
    ScanSummary summary;
    ResultRef analysis;
    QVector<qint64> timestamps;
    QVector<int32_t> angles;
    quint32 written = 0;
    {
        QMutexLocker locker(&m_stateMutex);
        dir = m_outputDir;
        request = m_request;
        summary = m_summary;
        analysis = m_analysis;
        timestamps = m_frameTimestamps;
        angles = m_frameAnglesMilliDeg;
        written = m_written.load();
    }
    if (dir.isEmpty()) {
        if (error) {
            *error = QStringLiteral("落盘目录未初始化");
        }
        return false;
    }

    QJsonObject root;
    root[QStringLiteral("scan")] = QJsonObject{
        {QStringLiteral("status"), status},
        {QStringLiteral("note"), note},
        {QStringLiteral("startedAtMs"), static_cast<double>(summary.startedAtMs)},
        {QStringLiteral("finishedAtMs"), static_cast<double>(summary.finishedAtMs)},
        {QStringLiteral("framesWritten"), static_cast<int>(written)},
        {QStringLiteral("framesReceived"), static_cast<int>(summary.framesReceived)},
        {QStringLiteral("framesExpected"), static_cast<int>(summary.framesExpected)},
        {QStringLiteral("droppedFrames"), static_cast<int>(summary.droppedFrames)},
        {QStringLiteral("stopKind"), QString::fromLatin1(stopKindName(summary.stopKind))},
        {QStringLiteral("faultCode"), static_cast<int>(summary.faultCode)},
    };

    root[QStringLiteral("recipe")] =
        QJsonObject{{QStringLiteral("snapshotJson"), request.recipeJson}};

    QJsonArray angleArray;
    for (int32_t milli : angles) {
        angleArray.append(static_cast<double>(milli) / 1000.0);
    }
    QJsonArray timeArray;
    for (qint64 ts : timestamps) {
        timeArray.append(static_cast<double>(ts));
    }

    root[QStringLiteral("geometry")] = QJsonObject{
        {QStringLiteral("startAngleDeg"), request.startAngleDeg},
        {QStringLiteral("endAngleDeg"), request.endAngleDeg},
        {QStringLiteral("frameAnglesDeg"), angleArray},
        {QStringLiteral("detectorWidth"), request.width},
        {QStringLiteral("detectorHeight"), request.height},
    };

    root[QStringLiteral("timing")] = QJsonObject{
        {QStringLiteral("frameIntervalMs"), request.frameIntervalMs},
        {QStringLiteral("frameTimestampsMs"), timeArray},
        {QStringLiteral("firstAngleDeg"), summary.firstAngleDeg},
        {QStringLiteral("lastAngleDeg"), summary.lastAngleDeg},
    };

    QJsonObject faults;
    faults[QStringLiteral("firstFaultCode")] = static_cast<int>(summary.faultCode);
    faults[QStringLiteral("faultText")] = scanFaultText(summary.faultCode);
    root[QStringLiteral("faults")] = faults;

    root[QStringLiteral("env")] = QJsonObject{
        {QStringLiteral("outputDir"), dir},
        {QStringLiteral("writtenAtMs"), static_cast<double>(nowMs())},
        {QStringLiteral("qtVersion"), QString::fromLatin1(qVersion())},
    };

    const qint64 totalBytes = scanout::directorySizeBytes(dir);
    root[QStringLiteral("integrity")] = QJsonObject{
        {QStringLiteral("fileCount"), static_cast<int>(written)},
        {QStringLiteral("totalBytes"), static_cast<double>(totalBytes)},
    };

    if (analysis) {
        root[QStringLiteral("analysis")] = QJsonObject{
            {QStringLiteral("ok"), analysis->ok},
            {QStringLiteral("frames"), static_cast<int>(analysis->frames)},
            {QStringLiteral("badFrames"), static_cast<int>(analysis->badFrames)},
            {QStringLiteral("minPixel"), analysis->minPixel},
            {QStringLiteral("maxPixel"), analysis->maxPixel},
            {QStringLiteral("meanPixel"), analysis->meanPixel},
            {QStringLiteral("note"), analysis->note},
        };
    }

    const QString path = dir + QStringLiteral("/AcquisitionManifest.json");
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) {
            *error = QStringLiteral("无法写 manifest：%1").arg(path);
        }
        return false;
    }
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size()) {
        if (error) {
            *error = QStringLiteral("manifest 写入不完整：%1").arg(path);
        }
        return false;
    }
    file.flush();
#if defined(Q_OS_UNIX)
    ::fsync(file.handle());
#endif
    file.close();

    CBCT_LOG_INFO("device", "manifest 已写 {}（{} 帧，{} 字节）", path.toStdString(), written,
                  totalBytes);
    return true;
}

void ProjectionWriter::applyFinishRequest()
{
    QString status;
    QString note;
    ScanSummary summary;
    bool abort = false;
    {
        QMutexLocker locker(&m_stateMutex);
        summary = m_summary;
        abort = m_abortRequested;
        m_finishRequested = false;
        m_abortRequested = false;
        m_active = false;
    }
    status = abort ? QStringLiteral("aborted")
                   : ((summary.faultCode == 0) ? QStringLiteral("completed")
                                               : QStringLiteral("fault"));

    // 等在线分析结果（最多等 2 s，拿不到就照常写 manifest）
    if (m_analysisProvider) {
        for (int i = 0; i < 40; ++i) {
            const ResultRef candidate = m_analysisProvider();
            if (candidate) {
                QMutexLocker locker(&m_stateMutex);
                m_analysis = candidate;
                break;
            }
            QThread::msleep(50);
        }
    }

    // 排空通道里剩下的帧（abort 时丢弃）
    if (!abort && m_channel) {
        FrameRef frame;
        while (m_channel->tryPop(frame)) {
            if (frame) {
                QString error;
                if (!writeOneFrame(frame, &error)) {
                    note = error;
                    status = QStringLiteral("fault");
                    break;
                }
            }
        }
    }

    QString error;
    if (!writeManifest(status, note.isEmpty() ? summary.note : note, &error)) {
        emit scanFinished(false, error);
        return;
    }
    emit scanFinished(status == QStringLiteral("completed"),
                      QStringLiteral("%1（%2 帧）").arg(status).arg(m_written.load()));
}

void ProjectionWriter::run()
{
    CBCT_LOG_INFO("device", "落盘线程启动");

    while (!isInterruptionRequested()) {
        bool beginPending = false;
        {
            QMutexLocker locker(&m_stateMutex);
            beginPending = m_beginPending;
            m_beginPending = false;
        }
        if (beginPending) {
            CBCT_LOG_DEBUG("device", "落盘进入扫描 {}", outputDir().toStdString());
        }

        FrameRef frame;
        const bool got = m_channel ? m_channel->pop(frame, 50) : false;
        if (got && frame) {
            QString error;
            if (!writeOneFrame(frame, &error)) {
                CBCT_LOG_ERROR("device", "落盘失败：{}", error.toStdString());
                ScanSummary summary;
                {
                    QMutexLocker locker(&m_stateMutex);
                    summary = m_summary;
                    m_abortRequested = true;
                }
                summary.note = error;
                requestAbort(summary);
            }
        }

        bool finish = false;
        {
            QMutexLocker locker(&m_stateMutex);
            finish = m_finishRequested;
        }
        if (finish) {
            applyFinishRequest();
        }
    }

    CBCT_LOG_INFO("device", "落盘线程退出");
}

} // namespace cbct
