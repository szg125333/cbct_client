#include "device/analysis/frame_analyzer_stub.h"

#include "common/log_service.h"

#include <algorithm>

namespace cbct {

namespace {
constexpr quint64 kSampleStride = 997; ///< 抽样步长（质数，分布均匀）
}

FrameAnalyzerStub::FrameAnalyzerStub(QObject *parent)
    : FrameAnalyzer(parent)
{
}

void FrameAnalyzerStub::beginScan(const ScanContext &context)
{
    m_context = context;
    m_frames = 0;
    m_badFrames = 0;
    m_min = 0.0;
    m_max = 0.0;
    m_sum = 0.0;
    m_samples = 0;

    CBCT_LOG_INFO("analysis", "beginScan scan={} 配方={} 计划帧={} 角度={:.1f}~{:.1f}", context.scanId,
                  context.recipeName.toStdString(), context.expectedFrames, context.startAngleDeg,
                  context.endAngleDeg);
}

void FrameAnalyzerStub::feedFrame(const FrameRef &frame)
{
    if (!frame || !frame->buffer) {
        return;
    }
    ++m_frames;

    const std::vector<uint16_t> &pixels = frame->buffer->pixels;
    if (pixels.empty()) {
        return;
    }

    bool anyNonZero = false;
    for (std::size_t i = 0; i < pixels.size(); i += kSampleStride) {
        const double v = static_cast<double>(pixels[i]);
        if (v > 0.0) {
            anyNonZero = true;
        }
        if (m_samples == 0) {
            m_min = v;
            m_max = v;
        } else {
            m_min = std::min(m_min, v);
            m_max = std::max(m_max, v);
        }
        m_sum += v;
        ++m_samples;
    }
    if (!anyNonZero) {
        ++m_badFrames;
    }

    if (m_frames % 50 == 0) {
        CBCT_LOG_INFO("analysis", "已分析 {} 帧（seq={} 角度={:.2f}° 来源={}）", m_frames,
                      frame->seq, frame->angleDeg, frame->angleFromPlc ? "PLC" : "推算");
    }
}

ResultRef FrameAnalyzerStub::finishScan()
{
    auto result = std::make_shared<AnalyzeResult>();
    result->ok = (m_badFrames == 0);
    result->frames = m_frames;
    result->badFrames = m_badFrames;
    result->minPixel = m_min;
    result->maxPixel = m_max;
    result->meanPixel = (m_samples > 0) ? (m_sum / static_cast<double>(m_samples)) : 0.0;
    result->note = QStringLiteral("模拟分析：抽样 %1 点").arg(static_cast<qulonglong>(m_samples));

    CBCT_LOG_INFO("analysis",
                  "finishScan 帧={} 坏帧={} 像素 min={:.0f} max={:.0f} mean={:.1f}（{}）",
                  result->frames, result->badFrames, result->minPixel, result->maxPixel,
                  result->meanPixel, result->note.toStdString());
    return result;
}

} // namespace cbct
