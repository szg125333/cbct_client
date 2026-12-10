/**
 * @file frame_analyzer_stub.h
 * @brief 在线分析的模拟实现：只统计与打日志，不接真算法
 *
 * 保留的能力足以验证链路：帧计数、像素极值/均值抽样、坏帧（全 0）判定。
 */
#ifndef CBCT_FRAME_ANALYZER_STUB_H
#define CBCT_FRAME_ANALYZER_STUB_H

#include "device/analysis/frame_analyzer.h"

namespace cbct {

class FrameAnalyzerStub : public FrameAnalyzer
{
    Q_OBJECT

public:
    explicit FrameAnalyzerStub(QObject *parent = nullptr);

    void beginScan(const ScanContext &context) override;
    void feedFrame(const FrameRef &frame) override;
    ResultRef finishScan() override;

private:
    ScanContext m_context;
    uint32_t m_frames = 0;
    uint32_t m_badFrames = 0;
    double m_min = 0.0;
    double m_max = 0.0;
    double m_sum = 0.0;
    quint64 m_samples = 0;
};

} // namespace cbct

#endif // CBCT_FRAME_ANALYZER_STUB_H
