/**
 * @file scan_output_dir.h
 * @brief 采集落盘目录规则：data/acquisitions/<YYYYMMDD-HHMMSS>_<短id>/
 *
 * 遵循项目既有约定：采集数据落**项目目录**（不是 AppData）。
 */
#ifndef CBCT_SCAN_OUTPUT_DIR_H
#define CBCT_SCAN_OUTPUT_DIR_H

#include <QString>

namespace cbct {
namespace scanout {

/// 在 rootDir 下新建一个扫描目录并返回其绝对路径；失败返回空串
QString makeScanDir(const QString &rootDir, const QString &tag, QString *error = nullptr);

/// 目录大小（字节，非递归以外的文件不计）
qint64 directorySizeBytes(const QString &dir);

/// 删除目录（仅用于带宽测试临时文件清理一类的自建内容）
bool removeDirectory(const QString &dir);

} // namespace scanout
} // namespace cbct

#endif // CBCT_SCAN_OUTPUT_DIR_H
