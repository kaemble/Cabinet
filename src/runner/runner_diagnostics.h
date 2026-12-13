#pragma once

#include "performance_stats.h"
#include <cstdint>
#include <array>
#include <optional>
#include <string>

// Observes execution and presentation without participating in frame pacing.
// Console and overlay measurements keep independent reporting windows.
class RunnerDiagnostics
{
public:
    enum class Stage { Events, Pump, Video, Lock, Convert, Upload, Draw, Overlay, Swap, Count };
    void record(Stage stage, std::uint64_t nanoseconds);

    explicit RunnerDiagnostics(bool enable_timing);
    bool timing_enabled() const
    {
        return timing.has_value();
    }
    bool active() const
    {
        return timing.has_value() || overlay.has_value();
    }

    void update_overlay(bool enabled, bool paused, std::string& text);
    void reset_workload();
    void pause_changed();
    void begin_iteration(bool paused, unsigned frames);
    void audio_queue(double milliseconds, double target_ms);
    void audio_underflow();
    void audio_gated();
    std::uint64_t begin_core(bool fast_forward, double deadline, double period);
    void end_core(std::uint64_t started);
    std::uint64_t begin_present() const;
    void end_present(std::uint64_t now, std::uint64_t started, unsigned executed, bool paused, unsigned frames);
    void skip_present();
    void report(bool final_report = false);

private:
    struct Sample
    {
        std::uint64_t total = 0, maximum = 0, calls = 0;
    };

    struct TimingWindow
    {
        std::array<Sample, static_cast<std::size_t>(Stage::Count)> stages{};
        unsigned presents = 0, runs = 0, repeats = 0, late = 0, underflows = 0, gated = 0, intervals = 0, paused = 0;
        unsigned idle_presents = 0, catchup_presents = 0, skipped_presents = 0, videos = 0;
        double core_sum = 0, core_max = 0, present_sum = 0, present_max = 0;
        double interval_sum = 0, interval_max = 0, queue_min = 1e9, queue_max = 0, interval_squared_sum = 0;
        double queue_target_ms = 0;
        std::uint64_t last_present = 0, report_at = 0;
    };

    std::optional<TimingWindow> timing;
    std::optional<PerformanceStats> overlay;
    unsigned before_frames = 0;
};
