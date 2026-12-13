#include "MeshletStreamingTelemetry.h"

#include <Debug.h>

MeshletStreamingTelemetry* g_meshletStreamingTelemetry = nullptr;

MeshletStreamingTelemetry::MeshletStreamingTelemetry()
{
    if (g_meshletStreamingTelemetry)
        Wolf::Debug::sendCriticalError("Can't instantiate MeshletStreamingTelemetry twice");
    g_meshletStreamingTelemetry = this;

    configurePlots();
}

void MeshletStreamingTelemetry::recordStreamedMeshlet(uint64_t byteCount) noexcept
{
    m_pendingMeshlets.fetch_add(1, std::memory_order_relaxed);
    m_pendingBytes.fetch_add(byteCount, std::memory_order_relaxed);
}

void MeshletStreamingTelemetry::flushToTracy()
{
    using clock = std::chrono::steady_clock;
    const auto now = clock::now();

    if (m_lastSampleTime == clock::time_point{})
    {
        m_lastSampleTime = now;
        m_pendingMeshlets.exchange(0, std::memory_order_acq_rel);
        m_pendingBytes.exchange(0, std::memory_order_acq_rel);
        return;
    }

    const std::chrono::duration<double> sinceLastSample = now - m_lastSampleTime;
    if (sinceLastSample.count() < m_sampleIntervalSeconds)
    {
        return;
    }
    m_lastSampleTime = now;

    const uint64_t meshlets = m_pendingMeshlets.exchange(0, std::memory_order_acq_rel);
    const uint64_t bytes = m_pendingBytes.exchange(0, std::memory_order_acq_rel);

    m_samples.push_back(Sample{now, meshlets, bytes});

    const auto windowDuration = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(m_windowSeconds));
    const auto cutoff = now - windowDuration;

    while (m_samples.size() > 1 && m_samples.front().timestamp < cutoff)
    {
        m_samples.pop_front();
    }

    uint64_t windowMeshlets = 0;
    uint64_t windowBytes = 0;
    for (const Sample& sample : m_samples)
    {
        windowMeshlets += sample.meshlets;
        windowBytes    += sample.bytes;
    }

    const std::chrono::duration<double> span = now - m_samples.front().timestamp;
    const double effectiveSeconds = span.count() > 0.0 ? span.count() : m_sampleIntervalSeconds;

    const double meshletsPerSec = static_cast<double>(windowMeshlets) / effectiveSeconds;
    const double bytesPerSec = static_cast<double>(windowBytes) / effectiveSeconds;

    PROFILE_PLOT("Meshlets streamed / s", static_cast<int64_t>(meshletsPerSec));
    PROFILE_PLOT("Streaming bandwidth / s", static_cast<int64_t>(bytesPerSec));
}

void MeshletStreamingTelemetry::configurePlots()
{
    PROFILE_PLOT_CONFIG("Meshlets streamed / s", tracy::PlotFormatType::Number, false, true, 0);
    PROFILE_PLOT_CONFIG("Streaming bandwidth / s", tracy::PlotFormatType::Memory, false, true, 0);
}
