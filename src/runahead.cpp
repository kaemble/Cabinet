#include "runahead.h"
#include "core_metadata.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <iostream>

bool deterministic_core(const std::filesystem::path& core)
{
    const auto name = core.stem().string();
    for (const auto known : deterministic_cores)
    {
        if (name == std::string(known) + "_libretro")
        {
            return true;
        }
    }
    return false;
}

template<class Ports>
auto RunAheadInput::dense_slot(Ports& ports, unsigned port, unsigned device, unsigned index, unsigned id)
    -> decltype(&ports.front().mask)
{
    if (port >= ports.size())
    {
        return nullptr;
    }
    auto& input = ports[port];
    if (device == RETRO_DEVICE_JOYPAD && index == 0)
    {
        if (id < input.buttons.size())
        {
            return &input.buttons[id];
        }
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
        {
            return &input.mask;
        }
    }
    if (device == RETRO_DEVICE_ANALOG)
    {
        if (index < input.sticks.size() && id < input.sticks[index].size())
        {
            return &input.sticks[index][id];
        }
        if (index == RETRO_DEVICE_INDEX_ANALOG_BUTTON && id < input.pressure.size())
        {
            return &input.pressure[id];
        }
    }
    return nullptr;
}

std::int16_t RunAheadInput::get(unsigned port, unsigned device, unsigned index, unsigned id) const
{
    if (const auto* entry = dense_slot(ports, port, device, index, id))
    {
        return entry->frame == frame ? entry->value : 0;
    }
    const auto found = other.find(Key{port, device, index, id});
    return found != other.end() && found->second.frame == frame ? found->second.value : 0;
}

void RunAheadInput::set(unsigned port, unsigned device, unsigned index, unsigned id, std::int16_t value)
{
    if (auto* entry = dense_slot(ports, port, device, index, id))
    {
        *entry = {frame, value};
        return;
    }
    other[Key{port, device, index, id}] = {frame, value};
}

template<class Operation>
auto RunAhead::measure(TimingSample TimingWindow::*sample, Operation operation)
{
    if (!timing)
    {
        return operation();
    }
    struct Measurement
    {
        TimingSample& sample;
        std::uint64_t started = SDL_GetTicksNS();
        ~Measurement()
        {
            const auto elapsed = SDL_GetTicksNS() - started;
            ++sample.calls;
            sample.total_ns += elapsed;
            sample.max_ns = std::max(sample.max_ns, elapsed);
        }
    } measurement{(*timing).*sample};
    return operation();
}

void RunAhead::run_core(decltype(&retro_run) run, bool output, bool speculative)
{
    if (output && !speculative)
    {
        run();
        return;
    }
    measure(speculative ? &TimingWindow::speculative_run : &TimingWindow::retained_run, run);
}

void RunAhead::enable_timing()
{
    timing.emplace().report_at = SDL_GetTicksNS();
}

void RunAhead::report_timing(bool final_report)
{
    if (!timing)
    {
        return;
    }
    const auto now = SDL_GetTicksNS();
    const auto elapsed = now - timing->report_at;
    if (!final_report && elapsed < 5000000000ull)
    {
        return;
    }
    if (timing->serialize_size.calls || timing->retained_run.calls)
    {
        const auto print = [](const char* name, const TimingSample& sample)
        {
            std::cout << ' ' << name << "_calls=" << sample.calls
                      << ' ' << name << "_ms(avg/max)=" << (sample.calls ? sample.total_ns / 1e6 / sample.calls : 0)
                      << '/' << sample.max_ns / 1e6;
        };
        std::cout << "[runahead] elapsed_s=" << elapsed / 1e9
                  << " state_bytes(last/max)=" << timing->state_bytes << '/' << timing->max_state_bytes;
        print("serialize_size", timing->serialize_size);
        print("retained_run", timing->retained_run);
        print("serialize", timing->serialize);
        print("speculative_run", timing->speculative_run);
        print("unserialize", timing->unserialize);
        std::cout << '\n' << std::flush;
    }
    *timing = {};
    timing->report_at = now;
}

void RunAhead::run(const SaveCore& core, unsigned frames, bool variable_size,
                  const std::function<void(bool, bool)>& execute)
{
    if (frames != requested_frames)
    {
        failed = false;
        error.clear();
        requested_frames = frames;
    }
    if (!frames || failed)
    {
        execute(true, false);
        return;
    }
    struct StateContext
    {
        bool& active;
        explicit StateContext(bool& active) : active(active)
        {
            active = true;
        }
        ~StateContext()
        {
            active = false;
        }
    };
    std::size_t size = state.size();
    if (state.empty())
    {
        StateContext context(state_operation);
        size = measure(&TimingWindow::serialize_size, core.serialize_size);
    }
    if (!size)
    {
        // Some cores need ordinary startup frames before states are available.
        execute(true, false);
        return;
    }
    if (size > SaveManager::max_state_size)
    {
        failed = true;
        error = "Run-ahead disabled: save state exceeds the memory limit";
        execute(true, false);
        return;
    }
    state.resize(size);
    execute(false, false);
    {
        StateContext context(state_operation);
        if (variable_size)
        {
            size = measure(&TimingWindow::serialize_size, core.serialize_size);
            if (!size || size > SaveManager::max_state_size)
            {
                failed = true;
                error = "Run-ahead disabled: core changed its save-state size";
                return;
            }
            state.resize(size);
        }
        if (timing)
        {
            timing->state_bytes = state.size();
            timing->max_state_bytes = std::max(timing->max_state_bytes, state.size());
        }
        if (!measure(&TimingWindow::serialize, [&] { return core.serialize(state.data(), state.size()); }))
        {
            failed = true;
            error = "Run-ahead disabled: core could not save state";
            return;
        }
    }
    const auto restore = [&]
    {
        StateContext context(state_operation);
        return measure(&TimingWindow::unserialize, [&] { return core.unserialize(state.data(), state.size()); });
    };
    try
    {
        for (unsigned frame = 0; frame < std::min(frames, 3u); ++frame)
        {
            execute(frame + 1 == std::min(frames, 3u), true);
        }
    }
    catch (...)
    {
        if (!restore())
        {
            throw StateRecoveryError("Run-ahead could not restore the retained state");
        }
        throw;
    }
    if (!restore())
    {
        failed = true;
        throw StateRecoveryError("Run-ahead could not restore the retained state");
    }
}
