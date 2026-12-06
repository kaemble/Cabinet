#pragma once
#include "save_manager.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

bool deterministic_core(const std::filesystem::path& core);

class RunAheadInput
{
public:
    void next_frame()
    {
        ++frame;
    }
    std::int16_t get(unsigned port, unsigned device, unsigned index, unsigned id) const;
    void set(unsigned port, unsigned device, unsigned index, unsigned id, std::int16_t value);

private:
    struct Entry
    {
        std::uint64_t frame = 0;
        std::int16_t value = 0;
    };
    struct Port
    {
        std::array<Entry, 16> buttons;
        Entry mask;
        std::array<std::array<Entry, 2>, 2> sticks;
        std::array<Entry, 16> pressure;
    };

    static constexpr unsigned dense_ports = 8;
    using Key = std::tuple<unsigned, unsigned, unsigned, unsigned>;
    template<class Ports>
    static auto dense_slot(Ports& ports, unsigned port, unsigned device, unsigned index, unsigned id)
        -> decltype(&ports.front().mask);

    std::uint64_t frame = 0;
    std::array<Port, dense_ports> ports{};
    std::map<Key, Entry> other;
};

class RunAhead
{
public:
    using Execute = std::function<void(bool output, bool speculative)>;
    bool state_operation = false;
    bool failed = false;
    std::string error;
    void run(const SaveCore& core, unsigned frames, bool variable_size, const Execute& execute);
    void preempt(const SaveCore& core, unsigned frames, bool variable_size, bool input_changed, const Execute& execute);
    void clear_history()
    {
        history_depth = 0;
    }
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
        TimingSample serialize_size, serialize, unserialize, retained_run, speculative_run, replay_run;
        std::size_t state_bytes = 0, max_state_bytes = 0;
        std::uint64_t report_at = 0;
    };

    template<class Operation>
    auto measure(TimingSample TimingWindow::*sample, Operation operation);

    std::optional<TimingWindow> timing;
    bool save(const SaveCore& core, std::vector<char>& snapshot);
    bool restore(const SaveCore& core, const std::vector<char>& snapshot);
    std::vector<char> state;
    unsigned requested_frames = 0;
    std::array<std::vector<char>, 3> history;
    unsigned preempt_frames = 0, oldest = 0, history_depth = 0;
    std::size_t preempt_size = 0;
};
