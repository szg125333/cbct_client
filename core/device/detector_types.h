/**
 * @file detector_types.h
 * @brief 平板采集相关类型：内部状态机 + 一次采集的运行参数
 */
#ifndef CBCT_DETECTOR_TYPES_H
#define CBCT_DETECTOR_TYPES_H

#include <QMetaType>
#include <QString>
#include <cstdint>

namespace cbct {

/**
 * @enum DetectorState
 * @brief 模拟器自身状态（内部使用，UI 只消费 ScanState）
 */
enum class DetectorState {
    Idle,
    ApplyingParams,
    Initializing,
    Running,
    Finished,
    Error
};

/**
 * @struct DetectorRunParams
 * @brief 一次采集的节拍与角度兜底参数
 *
 * 节拍来自「PLC 实测角速度 ÷ 配方步长」的推导值；拿不到 PLC 角度时，
 * 用 fallbackStartAngleDeg + fallbackStepDeg × seq 兜底（并标记为推算值）。
 */
struct DetectorRunParams {
    int intervalMs = 25;              ///< 出帧间隔
    double fallbackStartAngleDeg = 0.0; ///< 兜底起始角
    double fallbackStepDeg = 0.5;     ///< 兜底角步长
    int poolTimeoutMs = 5000;         ///< 取缓冲池块的超时（超时判下游异常）
    uint32_t maxFrames = 0;           ///< 本次最多产多少帧（0 = 数据源全部）
};

} // namespace cbct

Q_DECLARE_METATYPE(cbct::DetectorRunParams)

#endif // CBCT_DETECTOR_TYPES_H
