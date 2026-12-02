#pragma once
#include "save_manager.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

bool deterministic_core(const std::filesystem::path& core);

class RunAhead
{
public:
    bool state_operation = false;
    bool failed = false;
    std::string error;
    void run(const SaveCore& core, unsigned frames, bool variable_size,
             const std::function<void(bool output, bool speculative)>& execute);
    void run_core(decltype(&retro_run) run, bool output, bool speculative);
    void enable_timing();
    void report_timing(bool final_report = false);

private:
    struct TimingSample
    {
        std::uint64_t calls = 0, total_ns = 0, max_ns = 0;
    };

    struct TimingWindow
    {
        TimingSample serialize_size, serialize, unserialize, retained_run, speculative_run;
        std::size_t state_bytes = 0, max_state_bytes = 0;
        std::uint64_t report_at = 0;
    };

    template<class Operation>
    auto measure(TimingSample TimingWindow::*sample, Operation operation);

    std::optional<TimingWindow> timing;
    std::vector<char> state;
    unsigned requested_frames = 0;
};
