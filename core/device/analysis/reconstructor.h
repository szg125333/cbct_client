/**
 * @file reconstructor.h
 * @brief 离线重建接口（**本阶段只有定义，不接任何算法**）
 *
 * 与 FrameAnalyzer 的区别：
 * - 输入是「一次扫描的完整投影 + 几何」，通常从磁盘读（采集期零内存占用）
 * - 耗时秒~分钟级，**不在采集期运行**，卡住也不影响采集
 * - 输出是体数据，用 shared_ptr<const> 传递（512³ short ≈ 256 MB，禁止值拷贝）
 *
 * 真正实现（FDK 等）不在本次范围内。
 */
#ifndef CBCT_RECONSTRUCTOR_H
#define CBCT_RECONSTRUCTOR_H

#include <QString>

#include <cstdint>
#include <memory>
#include <vector>

namespace cbct {

/// 重建输入：一次扫描的描述（数据从磁盘按路径读）
struct ReconRequest {
    QString scanDir;              ///< 采集目录（含 .his 序列与 manifest）
    uint32_t frames = 0;          ///< 参与重建的帧数
    double startAngleDeg = 0.0;
    double endAngleDeg = 0.0;
    double voxelSizeMm = 0.3;
    int volumeSize = 256;
};

/// 重建输出：体数据
struct VolumeData {
    int dims[3] = {0, 0, 0};
    double spacing[3] = {1.0, 1.0, 1.0};
    double origin[3] = {0.0, 0.0, 0.0};
    std::vector<int16_t> voxels; ///< HU 值
};

using VolumeRef = std::shared_ptr<const VolumeData>;

class Reconstructor
{
public:
    virtual ~Reconstructor() = default;

    /// 是否已实现（本阶段恒为 false，调用方据此给出明确提示）
    virtual bool available() const = 0;

    /// 同步重建（调用点须在自己的线程里，不得在 UI/plc 线程调用）
    virtual bool reconstruct(const ReconRequest &request, VolumeRef *out, QString *error) = 0;
};

} // namespace cbct

#endif // CBCT_RECONSTRUCTOR_H
