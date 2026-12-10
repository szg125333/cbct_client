#include "device/image/scan_output_dir.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QRandomGenerator>

namespace cbct {
namespace scanout {

QString makeScanDir(const QString &rootDir, const QString &tag, QString *error)
{
    if (rootDir.isEmpty()) {
        if (error) {
            *error = QStringLiteral("落盘根目录为空");
        }
        return QString();
    }

    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const quint32 salt = QRandomGenerator::global()->generate() & 0xFFFFFFu;
    const QString suffix = QString::number(salt, 16).rightJustified(6, QLatin1Char('0'));

    QString name = stamp + QLatin1Char('_') + suffix;
    if (!tag.isEmpty()) {
        name += QLatin1Char('_') + tag;
    }

    const QString dir = rootDir + QLatin1Char('/') + name;
    if (!QDir().mkpath(dir)) {
        if (error) {
            *error = QStringLiteral("无法创建采集目录：%1").arg(dir);
        }
        return QString();
    }
    return dir;
}

qint64 directorySizeBytes(const QString &dir)
{
    qint64 total = 0;
    const QDir d(dir);
    const QFileInfoList files = d.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    for (const QFileInfo &info : files) {
        total += info.size();
    }
    return total;
}

bool removeDirectory(const QString &dir)
{
    if (dir.isEmpty()) {
        return false;
    }
    QDir d(dir);
    return d.removeRecursively();
}

} // namespace scanout
} // namespace cbct
