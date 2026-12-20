/**
 * @file app_paths.h
 * @brief 全局路径约定：应用数据目录、配方 JSON、SQLite、模拟投影目录等
 *
 * 所有“文件放哪”集中在这里，避免魔法字符串散落各处。
 * 以后新增配置/日志/库文件，也在此增加 xxxPath()。
 */
#ifndef CBCT_APP_PATHS_H
#define CBCT_APP_PATHS_H

#include <QString>
#include <QtGlobal>

namespace cbct {
namespace paths {

/// 默认文件名常量（相对应用数据目录）
extern const char kRecipeFileName[];             ///< "recipes.json"
extern const char kDeviceConfigFileName[];       ///< "device_config.json"（预留）
extern const char kLogFileName[];                ///< "client.log"（预留）
extern const char kDbFileName[];                 ///< "client.db"（SQLite 主库）
extern const char kDefaultSimulatedProjectionDir[]; ///< 模拟投影默认目录
extern const char kAcquisitionRootDir[];         ///< 采集落盘根目录
extern const char kDefaultPlcHost[];             ///< PLC 默认主机
extern const char kDefaultPlcPort[];             ///< PLC 默认端口

/// 应用本地数据根目录（QStandardPaths::AppLocalDataLocation）
/// 依赖 main 里设置的组织名 "CBCT" + 应用名 "CBCT Client"
QString appDataDir();

/// 完整路径拼接：appDataDir() + "/" + 文件名
QString recipeStoragePath();
QString deviceConfigPath();
QString logFilePath();
/// SQLite 完整路径：appDataDir() + "/client.db"
QString databaseFilePath();

/// 写文件前确保父目录存在
bool ensureDirFor(const QString &filePath);

/// OIS 下载根目录：环境变量 CBCT_OIS_DOWNLOAD_DIR → 默认项目 data/ois_downloads/
QString oisDownloadRootDir();

/// 采集落盘根目录：环境变量 CBCT_ACQ_DIR → 默认项目 data/acquisitions/
QString acquisitionRootDir();

/**
 * PLC（云端模拟器）连接参数。
 * 优先级：环境变量 CBCT_PLC_HOST / CBCT_PLC_PORT → 默认 47.100.193.91:1502
 */
QString plcHost();
quint16 plcPort();

/**
 * 模拟投影数据目录（HIS 序列）。
 * 优先级：setSimulatedProjectionDir → 环境变量 CBCT_SIM_PROJ_DIR → 默认
 */
QString simulatedProjectionDir();
void setSimulatedProjectionDir(const QString &dir);

} // namespace paths
} // namespace cbct

#endif // CBCT_APP_PATHS_H
