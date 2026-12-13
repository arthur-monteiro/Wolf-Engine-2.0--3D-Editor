#pragma once

#include <atomic>
#include <chrono>
#include <deque>

#include <ProfilerCommon.h>

class MeshletStreamingTelemetry
{
public:
    MeshletStreamingTelemetry();

    void recordStreamedMeshlet(uint64_t byteCount) noexcept;
    void flushToTracy();

private:
    static void configurePlots();

    struct Sample
    {
        std::chrono::steady_clock::time_point timestamp;
        uint64_t meshlets;
        uint64_t bytes;
    };

    const double m_windowSeconds = 5.0f;

    std::atomic<uint64_t> m_pendingMeshlets{0};
    std::atomic<uint64_t> m_pendingBytes{0};

    std::chrono::steady_clock::time_point m_lastSampleTime{};
    std::chrono::steady_clock::time_point m_lastPlotFlushTime{};
    float m_sampleIntervalSeconds = 0.5f;
    std::deque<Sample> m_samples;
};

extern MeshletStreamingTelemetry* g_meshletStreamingTelemetry;