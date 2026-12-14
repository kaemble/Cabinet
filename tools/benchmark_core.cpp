#include "libretro.h"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <string_view>
#include <system_error>

#ifdef CABINET_REALTIME
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <vector>
#include "benchmark_realtime.h"
#include "benchmark_present.h"
#endif

namespace
{
const char* required_environment(const char* name)
{
    const auto* value = std::getenv(name);
    if (!value || !*value)
    {
        std::fprintf(stderr, "Benchmark wrapper requires %s\n", name);
        std::_Exit(EXIT_FAILURE);
    }
    return value;
}

unsigned long long count_option(const char* name)
{
    const std::string_view text(required_environment(name));
    unsigned long long value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size())
    {
        std::fprintf(stderr, "Invalid benchmark count: %s\n", name);
        std::_Exit(EXIT_FAILURE);
    }
    return value;
}

void* core_symbol(const char* name)
{
    static auto* library = dlopen(required_environment("CABINET_BENCHMARK_CORE"), RTLD_NOW | RTLD_LOCAL);
    if (!library)
    {
        std::fprintf(stderr, "Cannot load benchmark core: %s\n", dlerror());
        std::_Exit(EXIT_FAILURE);
    }
    auto* symbol = dlsym(library, name);
    if (!symbol)
    {
        std::fprintf(stderr, "Missing core symbol %s: %s\n", name, dlerror());
        std::_Exit(EXIT_FAILURE);
    }
    return symbol;
}

template <auto entry_point, typename... Args> auto forward(const char* name, Args... args)
{
    static const auto function = reinterpret_cast<decltype(entry_point)>(core_symbol(name));
    return function(args...);
}

retro_environment_t frontend_environment = nullptr;
retro_hw_context_type video_context = RETRO_HW_CONTEXT_NONE;

#ifndef CABINET_REALTIME
bool retroarch_fast_forward()
{
    static const bool enabled = std::getenv("CABINET_BENCHMARK_RETROARCH_FAST_FORWARD") != nullptr;
    return enabled;
}

void request_fast_forward()
{
    retro_fastforwarding_override fast_forward{0.0f, true, false, true};
    if (!frontend_environment(RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE, &fast_forward))
    {
        std::fprintf(stderr, "RetroArch rejected benchmark fast-forward\n");
        std::_Exit(EXIT_FAILURE);
    }
}

bool fast_forward_active()
{
    bool enabled = false;
    return frontend_environment(RETRO_ENVIRONMENT_GET_FASTFORWARDING, &enabled) && enabled;
}

void require_fast_forward()
{
    if (!fast_forward_active())
    {
        std::fprintf(stderr, "RetroArch did not activate benchmark fast-forward\n");
        std::_Exit(EXIT_FAILURE);
    }
}
#endif

bool content_loaded(bool loaded)
{
#ifndef CABINET_REALTIME
    if (loaded && retroarch_fast_forward())
    {
        request_fast_forward();
    }
#endif
    return loaded;
}

bool environment(unsigned command, void* data)
{
#ifndef CABINET_REALTIME
    if (command == RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE && retroarch_fast_forward())
    {
        return true;
    }
    if (command == RETRO_ENVIRONMENT_GET_FASTFORWARDING && data)
    {
        // Keep fast-forward queries consistent during core startup.
        *static_cast<bool*>(data) = true;
        return true;
    }
#endif
    const bool accepted = frontend_environment(command, data);
#ifdef CABINET_REALTIME
    if (accepted && command == RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO && data)
    {
        realtime::fps = static_cast<retro_system_av_info*>(data)->timing.fps;
    }
#endif
    if (accepted && command == RETRO_ENVIRONMENT_SET_HW_RENDER && data)
    {
        video_context = static_cast<retro_hw_render_callback*>(data)->context_type;
    }
    return accepted;
}

const char* video_api()
{
    switch (video_context)
    {
    case RETRO_HW_CONTEXT_NONE:
        return "software";
    case RETRO_HW_CONTEXT_OPENGL:
    case RETRO_HW_CONTEXT_OPENGL_CORE:
    case RETRO_HW_CONTEXT_OPENGLES2:
    case RETRO_HW_CONTEXT_OPENGLES3:
    case RETRO_HW_CONTEXT_OPENGLES_VERSION:
        return "opengl";
    case RETRO_HW_CONTEXT_VULKAN:
        return "vulkan";
    default:
        return "unsupported";
    }
}
}

void retro_set_environment(retro_environment_t callback)
{
    frontend_environment = callback;
    forward<&retro_set_environment>("retro_set_environment", environment);
}

void retro_run()
{
    static const auto run = reinterpret_cast<decltype(&retro_run)>(core_symbol("retro_run"));
    static const auto warmup = count_option("CABINET_BENCHMARK_WARMUP");
    static const auto frames = count_option("CABINET_BENCHMARK_FRAMES");
    static unsigned long long calls = 0;
    static std::chrono::steady_clock::time_point started;

#ifdef CABINET_REALTIME
    if (!calls)
    {
        realtime::prepare(frames);
    }
#else
    if (!calls && retroarch_fast_forward() && !fast_forward_active())
    {
        // Some builds reset the override during startup. Give the runloop
        // an iteration to apply it without advancing the game.
        static bool retried = false;
        if (retried)
        {
            require_fast_forward();
        }
        request_fast_forward();
        retried = true;
        return;
    }
    if (calls == warmup && calls && retroarch_fast_forward())
    {
        require_fast_forward();
    }
#endif
    const auto now = std::chrono::steady_clock::now();
#ifdef CABINET_REALTIME
    const auto timestamp = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
#endif
    if (calls == warmup)
    {
        started = now;
    }
    if (calls == warmup + frames)
    {
#ifdef CABINET_REALTIME
        realtime::measuring = false;
        realtime::finish(timestamp);
#else
        if (retroarch_fast_forward())
        {
            require_fast_forward();
        }
#endif
        const double elapsed = std::chrono::duration<double>(now - started).count();
        auto* output = std::fopen(required_environment("CABINET_BENCHMARK_METRICS"), "w");
        if (!output)
        {
            std::perror("Cannot write benchmark metrics");
            std::_Exit(EXIT_FAILURE);
        }
        const int written = std::fprintf(output,
            "{\"warmup_core_calls\":%llu,\"core_calls\":%llu,\"measured_s\":%.17g,\"video_api\":\"%s\"}\n",
            warmup, frames, elapsed, video_api());
        const int closed = std::fclose(output);
        if (written < 0 || closed != 0)
        {
            std::perror("Cannot finish benchmark metrics");
            std::_Exit(EXIT_FAILURE);
        }
        // The next call boundary includes the final frame's frontend work. Stop
        // here because frontend frame limits count different things. Isolated
        // benchmark profiles allow skipping teardown without saving game data.
        std::fflush(nullptr);
        std::_Exit(EXIT_SUCCESS);
    }
#ifdef CABINET_REALTIME
    realtime::run(run, calls, warmup, timestamp);
#else
    run();
#endif
    ++calls;
}

void retro_init()
{
    forward<&retro_init>("retro_init");
}

void retro_deinit()
{
    forward<&retro_deinit>("retro_deinit");
}

unsigned retro_api_version()
{
    return forward<&retro_api_version>("retro_api_version");
}

void retro_get_system_info(retro_system_info* info)
{
    forward<&retro_get_system_info>("retro_get_system_info", info);
}

void retro_get_system_av_info(retro_system_av_info* info)
{
    forward<&retro_get_system_av_info>("retro_get_system_av_info", info);
#ifdef CABINET_REALTIME
    realtime::fps = info->timing.fps;
#endif
}

void retro_set_video_refresh(retro_video_refresh_t callback)
{
#ifdef CABINET_REALTIME
    realtime::refresh = callback;
    callback = realtime::video;
#endif
    forward<&retro_set_video_refresh>("retro_set_video_refresh", callback);
}

void retro_set_audio_sample(retro_audio_sample_t callback)
{
#ifdef CABINET_REALTIME
    realtime::submit_audio_sample = callback;
    if (callback)
    {
        callback = realtime::audio_sample;
    }
#endif
    forward<&retro_set_audio_sample>("retro_set_audio_sample", callback);
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t callback)
{
#ifdef CABINET_REALTIME
    realtime::submit_audio_batch = callback;
    if (callback)
    {
        callback = realtime::audio_batch;
    }
#endif
    forward<&retro_set_audio_sample_batch>("retro_set_audio_sample_batch", callback);
}

void retro_set_input_poll(retro_input_poll_t callback)
{
    forward<&retro_set_input_poll>("retro_set_input_poll", callback);
}

void retro_set_input_state(retro_input_state_t callback)
{
#ifdef CABINET_REALTIME
    realtime::read_input = callback;
    callback = realtime::input;
#endif
    forward<&retro_set_input_state>("retro_set_input_state", callback);
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
    forward<&retro_set_controller_port_device>("retro_set_controller_port_device", port, device);
}

void retro_reset()
{
    forward<&retro_reset>("retro_reset");
}

size_t retro_serialize_size()
{
    return forward<&retro_serialize_size>("retro_serialize_size");
}

bool retro_serialize(void* data, size_t size)
{
    return forward<&retro_serialize>("retro_serialize", data, size);
}

bool retro_unserialize(const void* data, size_t size)
{
    return forward<&retro_unserialize>("retro_unserialize", data, size);
}

void retro_cheat_reset()
{
    forward<&retro_cheat_reset>("retro_cheat_reset");
}

void retro_cheat_set(unsigned index, bool enabled, const char* code)
{
    forward<&retro_cheat_set>("retro_cheat_set", index, enabled, code);
}

bool retro_load_game(const retro_game_info* game)
{
    return content_loaded(forward<&retro_load_game>("retro_load_game", game));
}

bool retro_load_game_special(unsigned type, const retro_game_info* info, size_t count)
{
    return content_loaded(forward<&retro_load_game_special>("retro_load_game_special", type, info, count));
}

void retro_unload_game()
{
    forward<&retro_unload_game>("retro_unload_game");
}

unsigned retro_get_region()
{
    return forward<&retro_get_region>("retro_get_region");
}

void* retro_get_memory_data(unsigned id)
{
    return forward<&retro_get_memory_data>("retro_get_memory_data", id);
}

size_t retro_get_memory_size(unsigned id)
{
    return forward<&retro_get_memory_size>("retro_get_memory_size", id);
}
