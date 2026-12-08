#include "async_audio.h"
#include "audio_output.h"
#include <algorithm>
#include <cmath>

void AsyncAudio::configure(const retro_audio_callback& value)
{
    requested = value;
    pending = true;
}

bool AsyncAudio::registered() const
{
    return requested.callback != nullptr;
}

void AsyncAudio::set_enabled(bool active)
{
    if (pumping)
    {
        return;
    }
    if (pending)
    {
        const auto previous = callbacks;
        const bool was_enabled = enabled;
        enabled = false;
        callbacks = {};
        if (was_enabled && previous.set_state)
        {
            previous.set_state(false);
        }
        callbacks = requested;
        pending = false;
    }
    const bool next = active && callbacks.callback;
    if (next != enabled)
    {
        enabled = next;
        next_service = next ? 0 : std::numeric_limits<std::uint64_t>::max();
        if (callbacks.set_state)
        {
            callbacks.set_state(next);
        }
    }
    if (!enabled)
    {
        next_service = std::numeric_limits<std::uint64_t>::max();
    }
}

void AsyncAudio::pump(AudioOutput& output, std::uint64_t now)
{
    if (!enabled || pending || pumping || now < next_service || !output)
    {
        return;
    }
    struct PumpGuard
    {
        bool& pumping;
        explicit PumpGuard(bool& pumping) : pumping(pumping)
        {
            pumping = true;
        }
        ~PumpGuard()
        {
            pumping = false;
        }
    } guard(pumping);
    constexpr std::uint64_t retry_ns = 10000000;
    const double queued = output.queue_ms();
    const double target_ms = output.queue_target_ms();
    if (queued >= 2 * target_ms)
    {
        next_service = now + retry_ns;
        return;
    }

    const double before = output.produced_ms();
    double produced = 0;
    // Coalesce tiny writes, but give cores that supply full batches time to refill.
    for (unsigned count = 0; count < 4096 && !pending && produced < 2.0; ++count)
    {
        output.collect_samples(callbacks.callback);
        const double total = output.produced_ms() - before;
        if (total <= produced)
        {
            break;
        }
        produced = total;
    }
    if (produced <= 0)
    {
        next_service = now + retry_ns;
        return;
    }

    // Playback and core clocks can drift. Steer the callback rate gently between
    // device reads without treating each drop in queue depth as a refill deadline.
    const double correction = output.started() ? .005 * std::clamp((queued - target_ms) / target_ms, -1.0, 1.0) : 0;
    const auto interval = static_cast<std::uint64_t>(std::max(1ll, std::llround(produced * 1e6 * (1 + correction))));
    const auto deadline = next_service ? next_service : now;
    // Keep the sample clock across small wake delays and bound catch-up after stalls.
    next_service = std::max(deadline + interval, now + interval - interval / 4);
}

std::uint64_t AsyncAudio::next_wake() const
{
    return enabled ? next_service : std::numeric_limits<std::uint64_t>::max();
}

void AsyncAudio::clear()
{
    set_enabled(false);
    requested = callbacks = {};
    pending = false;
    next_service = std::numeric_limits<std::uint64_t>::max();
}
