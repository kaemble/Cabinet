#include "async_audio.h"
#include "audio_output.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

static AsyncAudio* source;
static AudioOutput* output;
static unsigned calls = 0, replacement_calls = 0, scalar_calls = 0;
static bool produce = true, remove_during_callback = false;
static unsigned batch_frames = 480;
static std::vector<bool> states, replacement_states;

static void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

static void render_audio()
{
    ++calls;
    if (produce)
    {
        static const std::array<std::int16_t, 1600> samples{};
        output->submit(samples.data(), batch_frames, false);
    }
    if (remove_during_callback)
    {
        source->configure({});
    }
}

int main()
{
    try
    {
        require(SDL_Init(SDL_INIT_AUDIO), SDL_GetError());
        {
            SDL_AudioSpec format{SDL_AUDIO_S16, 2, 48000};
            AudioOutput audio(SDL_CreateAudioStream(&format, &format));
            require(static_cast<bool>(audio), SDL_GetError());
            audio.set_sample_rate(48000);
            AsyncAudio notifications;
            source = &notifications;
            output = &audio;
            const retro_audio_callback callbacks{render_audio, [](bool active) { states.push_back(active); }};
            notifications.configure(callbacks);
            require(notifications.registered() && states.empty(), "Registration activated audio before the device was ready");
            notifications.pump(audio, SDL_GetTicksNS());
            require(calls == 0, "Inactive audio callback ran");
            notifications.set_enabled(true);
            notifications.set_enabled(true);
            require(states == std::vector<bool>{true}, "Repeated enable duplicated state notifications");
            batch_frames = 800;
            const std::uint64_t first_service = 1000000000;
            const std::uint64_t batch_ns = 16666667;
            for (unsigned batch = 0; batch < 4; ++batch)
            {
                const auto due = first_service + batch * batch_ns;
                notifications.pump(audio, due);
                require(calls == batch + 1 && notifications.next_wake() == due + batch_ns,
                        "A full audio batch did not advance the callback deadline");
                notifications.pump(audio, due + batch_ns - 1);
                require(calls == batch + 1, "Priming requested another full batch early");
            }
            require(audio.queue_target_ms() == 60 && audio.queue_ms() >= audio.queue_target_ms(),
                    "Scheduled callbacks could not prime the default audio queue");
            const auto late = notifications.next_wake() + 100000000;
            notifications.pump(audio, late);
            require(calls == 5 && notifications.next_wake() >= late + batch_ns * 3 / 4,
                    "Late audio service tried to catch up in a burst");

            for (unsigned batch = 0; batch < 3; ++batch)
            {
                render_audio();
            }
            const auto before_full = calls;
            const auto full_at = notifications.next_wake();
            notifications.pump(audio, full_at);
            require(calls == before_full && notifications.next_wake() > full_at, "A full queue still requested audio");
            notifications.set_enabled(false);
            require(states == std::vector<bool>({true, false}), "Pause did not disable the producer");
            require(notifications.next_wake() == std::numeric_limits<std::uint64_t>::max(), "Inactive source kept waking the runner");
            audio.reset(true);
            notifications.pump(audio, SDL_GetTicksNS());
            require(calls == before_full, "Paused source produced audio");
            notifications.set_enabled(true);
            const auto resumed = late + 1000000000;
            notifications.pump(audio, resumed);
            require(calls == before_full + 1 && notifications.next_wake() == resumed + batch_ns,
                    "Resume did not restart with one paced audio batch");
            notifications.pump(audio, resumed + batch_ns - 1);
            require(calls == before_full + 1, "Resume refilled the audio queue in a burst");
            produce = false;
            notifications.pump(audio, notifications.next_wake());
            require(calls == before_full + 2, "A non-producing callback spun");
            notifications.pump(audio, 0);
            require(calls == before_full + 2, "Empty producer ignored its retry deadline");
            produce = true;
            batch_frames = 1;
            const auto before_tiny = calls;
            notifications.pump(audio, notifications.next_wake());
            require(calls - before_tiny >= 96 && calls - before_tiny <= 97,
                    "Small callback batches did not coalesce into one service");
            batch_frames = 480;
            notifications.configure({[]
                                     {
                                         ++replacement_calls;
                                         render_audio();
                                     }, [](bool active) { replacement_states.push_back(active); }});
            notifications.set_enabled(true);
            require(states.back() == false && replacement_states == std::vector<bool>{true},
                    "Replacement did not deactivate the old callback and activate the new one");
            audio.reset(true);
            notifications.pump(audio, notifications.next_wake());
            require(replacement_calls == 1, "Replacement callback did not produce audio");
            audio.reset(true);
            remove_during_callback = true;
            const auto before_remove = replacement_calls;
            notifications.pump(audio, notifications.next_wake());
            require(replacement_calls == before_remove + 1 && !notifications.registered(),
                    "Unregistered callback was invoked again during the pump");
            notifications.set_enabled(true);
            require(replacement_states == std::vector<bool>({true, false}), "Unregistration did not stop the old producer");
            remove_during_callback = false;
            notifications.configure(callbacks);
            notifications.set_enabled(true);
            notifications.clear();
            require(states.back() == false && !notifications.registered(), "Shutdown left an active callback");

            audio.reset(true);
            audio.set_queue_latency(20);
            notifications.configure(callbacks);
            notifications.set_enabled(true);
            for (std::uint64_t now = 0; now < 40000000; now += 10000000)
            {
                notifications.pump(audio, now);
            }
            const auto before_limit = calls;
            notifications.pump(audio, 40000000);
            require(audio.queue_ms() == 40 && calls == before_limit, "Callback audio ignored the lower queue target");
            audio.set_queue_latency(60);
            notifications.pump(audio, notifications.next_wake());
            require(calls == before_limit + 1, "Runtime latency increase did not resume callback audio");
            audio.set_queue_latency(1);
            const auto after_increase = calls;
            notifications.pump(audio, notifications.next_wake());
            require(calls == after_increase, "Runtime latency decrease did not throttle callback audio");
            audio.set_core_minimum_latency(80);
            notifications.pump(audio, notifications.next_wake());
            require(calls == after_increase + 1, "Callback audio ignored the core latency minimum");
            notifications.clear();
        }
        {
            AudioOutput audio;
            audio.set_queue_latency(1);
            require(audio.open(48000, 80), SDL_GetError());
            SDL_AudioSpec spec{};
            int frames = 0;
            require(audio.device_format(spec, frames) && spec.freq > 0 && frames > 0, "Missing device period");
            const double floor = std::max(1.0, 2000.0 * frames / spec.freq);
            require(audio.queue_target_ms() == floor && audio.queue_target_ms(5) == std::max(floor, 200.0),
                    "Audio latency must cover two device periods and one frame for frame-based output");
            audio.set_core_minimum_latency(1000);
            require(audio.queue_target_ms() == std::max(floor, 512.0), "Core latency request was not bounded");
            audio.set_core_minimum_latency(0);
            require(audio.queue_target_ms() == floor, "Core latency reset did not restore the requested target");
            audio.set_queue_latency(512);
            require(audio.queue_target_ms() == std::max(floor, 512.0), "Runtime latency increase was ignored");
            audio.set_queue_latency(0);
            require(audio.queue_target_ms() == 60 && audio.queue_target_ms(5) == 600,
                    "Runtime Auto latency did not restore the default target");
            audio.set_queue_latency(1);
            require(audio.queue_target_ms() == floor, "Runtime latency decrease lost the device minimum");
        }
        {
            SDL_AudioSpec format{SDL_AUDIO_S16, 2, 48000};
            auto* stream = SDL_CreateAudioStream(&format, &format);
            require(stream, SDL_GetError());
            AudioOutput audio(stream);
            audio.set_sample_rate(48000);
            output = &audio;
            AsyncAudio notifications;
            notifications.configure({[]
            {
                const auto sample = static_cast<std::int16_t>(++scalar_calls);
                output->submit_sample(sample, -sample, false);
                const std::int16_t pair[]{sample, sample};
                output->submit(pair, 1, false);
                for (int i = 0; i < 1025; ++i)
                {
                    output->submit_sample(-sample, sample, false);
                }
            }, nullptr});
            notifications.set_enabled(true);
            for (unsigned batch = 0; batch < 3; ++batch)
            {
                notifications.pump(audio, notifications.next_wake());
            }
            require(scalar_calls == 3, "Callback audio did not count buffered samples toward the queue target");
            std::vector<std::int16_t> actual(scalar_calls * 1027 * 2);
            const auto bytes = static_cast<int>(actual.size() * sizeof(actual[0]));
            require(SDL_GetAudioStreamData(stream, actual.data(), bytes) == bytes, "Buffered callback samples were lost");
            auto value = actual.begin();
            for (std::int16_t sample = 1; sample <= static_cast<int>(scalar_calls); ++sample)
            {
                require(*value++ == sample && *value++ == -sample, "Scalar audio did not precede batch audio");
                require(*value++ == sample && *value++ == sample, "Batch audio was reordered");
                for (int i = 0; i < 1025; ++i)
                {
                    require(*value++ == -sample && *value++ == sample, "Scalar audio changed across a buffer flush");
                }
            }
        }
        SDL_Quit();
        std::cout << "Callback audio demand, lifecycle, replacement and empty/tiny batches passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
