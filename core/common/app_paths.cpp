#include "common/app_paths.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

namespace cbct {
namespace paths {

const char kRecipeFileName[] = "recipes.json";
const char kDeviceConfigFileName[] = "device_config.json";
const char kLogFileName[] = "client.log";
const char kDbFileName[] = "client.db";
const char kDefaultSimulatedProjectionDir[] = "/home/szg/code/cbct_client/data/catphan";
const char kOisDownloadRootDir[] = "/home/szg/code/cbct_client/data/ois_downloads";
const char kAcquisitionRootDir[] = "/home/szg/code/cbct_client/data/acquisitions";
const char kDefaultPlcHost[] = "47.100.193.91";
const char kDefaultPlcPort[] = "1502";

namespace {
/// 运行时覆盖的投影目录；空表示未设置
QString g_simulatedProjectionDir;
}

QString appDataDir()
{
    // 例如 /home/用户/.local/share/CBCT/CBCT Client
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
}

QString recipeStoragePath()
{
    return appDataDir() + QLatin1Char('/') + QLatin1String(kRecipeFileName);
}

QString deviceConfigPath()
{
    return appDataDir() + QLatin1Char('/') + QLatin1String(kDeviceConfigFileName);
}

QString logFilePath()
{
    return appDataDir() + QLatin1Char('/') + QLatin1String(kLogFileName);
}

QString databaseFilePath()
{
    return appDataDir() + QLatin1Char('/') + QLatin1String(kDbFileName);
}

QString oisDownloadRootDir()
{
    const QByteArray env = qgetenv("CBCT_OIS_DOWNLOAD_DIR");
    if (!env.isEmpty()) {
        return QString::fromLocal8Bit(env);
    }
    return QString::fromLatin1(kOisDownloadRootDir);
}

QString acquisitionRootDir()
{
    const QByteArray env = qgetenv("CBCT_ACQ_DIR");
    if (!env.isEmpty()) {
        return QString::fromLocal8Bit(env);
    }
    return QString::fromLatin1(kAcquisitionRootDir);
}

QString plcHost()
{
    const QByteArray env = qgetenv("CBCT_PLC_HOST");
    if (!env.isEmpty()) {
        return QString::fromLocal8Bit(env);
    }
    return QString::fromLatin1(kDefaultPlcHost);
}

quint16 plcPort()
{
    const QByteArray env = qgetenv("CBCT_PLC_PORT");
    if (!env.isEmpty()) {
        bool ok = false;
        const uint port = env.toUInt(&ok);
        if (ok && port > 0 && port <= 65535) {
            return static_cast<quint16>(port);
        }
    }
    return static_cast<quint16>(QString::fromLatin1(kDefaultPlcPort).toUInt());
}

bool ensureDirFor(const QString &filePath)
{
    const QFileInfo info(filePath);
    if (info.absolutePath().isEmpty()) {
        return false;
    }
    return QDir().mkpath(info.absolutePath());
}

QString simulatedProjectionDir()
{
    if (!g_simulatedProjectionDir.isEmpty()) {
        return g_simulatedProjectionDir;
    }
    const QByteArray env = qgetenv("CBCT_SIM_PROJ_DIR");
    if (!env.isEmpty()) {
        return QString::fromLocal8Bit(env);
    }
    return QString::fromLatin1(kDefaultSimulatedProjectionDir);
}

void setSimulatedProjectionDir(const QString &dir)
{
    g_simulatedProjectionDir = dir;
}

} // namespace paths
} // namespace cbct
