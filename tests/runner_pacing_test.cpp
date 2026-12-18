#include "runner_pacing.h"
#include "audio_output.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
#ifdef __linux__
#include <sys/prctl.h>
#endif

static void require(bool Condition, const char* Message)
{
    if (!Condition) throw std::runtime_error(Message);
}

#ifdef __linux__
static void test_timer_slack(RunnerPacing& pacing, AudioOutput& audio)
{
    const int original = prctl(PR_GET_TIMERSLACK);
    if (original < 0 || prctl(PR_SET_TIMERSLACK, static_cast<unsigned long>(SDL_NS_PER_MS)) != 0)
    {
        return;
    }

    std::array<double, 15> lateness{};
    for (auto& sample : lateness)
    {
        pacing.reset();
        pacing.finish_core(audio, 0);
        const auto now = SDL_GetTicksNS();
        pacing.finish_iteration(now, false, now);
        sample = SDL_GetTicksNS() - pacing.core_deadline();
    }
    require(prctl(PR_SET_TIMERSLACK, static_cast<unsigned long>(original)) == 0, "Could not restore timer slack");
    std::sort(lateness.begin(), lateness.end());
    require(lateness[lateness.size() / 2] < 500 * SDL_NS_PER_US, "Timer slack delayed most frame deadlines");
}
#endif

static void test_pacing()
{
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> Window(
        SDL_CreateWindow("Pacing test", 480, 420, 0), SDL_DestroyWindow);
    require(Window != nullptr, SDL_GetError());
    std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> Renderer(
        SDL_CreateRenderer(Window.get(), nullptr), SDL_DestroyRenderer);
    require(Renderer != nullptr, SDL_GetError());

    AudioOutput Audio;
    RunnerPacing Pacing(Window.get(), Renderer.get(), false);
    RunnerPacing::Settings Settings;
    Settings.vsync = false;
    Pacing.initialize_presenter(false, false);
    Pacing.update(Settings);

    const auto Initial = Pacing.core_deadline();
    Pacing.finish_core(Audio, 0);
    const auto Advanced = Pacing.core_deadline();
    require(std::abs(Advanced - Initial - 1e9 / 60) < 1,
        "Finishing a core run did not advance its content clock");
    Pacing.update(Settings);
    require(Pacing.core_deadline() == Advanced, "Unchanged settings reset the content clock");

#ifdef __linux__
    test_timer_slack(Pacing, Audio);
#endif
    Settings.frame_rate = 30;
    Pacing.update(Settings);
    require(std::abs(Pacing.core_period() - 1e9 / 30) < 1, "Core rate change did not reconfigure pacing");
    for (unsigned Index = 0; Index < 100; ++Index) Pacing.finish_core(Audio, 0);
    const auto BeforeEvent = Pacing.core_deadline();
    SDL_Event Event{};
    Event.type = SDL_EVENT_WINDOW_DISPLAY_CHANGED;
    Pacing.event(Event);
    Pacing.update(Settings);
    require(Pacing.core_deadline() < BeforeEvent && Pacing.core_deadline() <= SDL_GetTicksNS(),
        "Display change did not discard the previous display's deadlines");

    for (unsigned Index = 0; Index < 100; ++Index) Pacing.finish_core(Audio, 0);
    Pacing.reset();
    require(Pacing.core_due(0), "Resuming retained a future core deadline");
    Pacing.finish_core_work(Audio, true);
    require(!Pacing.core_due(0), "Audio gating did not defer core execution");

    Settings.fast_forward = true;
    Pacing.update(Settings);
    for (unsigned Index = 0; Index < 100; ++Index) Pacing.finish_core(Audio, 0);
    require(Pacing.core_due(0) && !Pacing.core_due(1),
        "Fast-forward must bypass clock deadlines while bounding each iteration to one run");
    const auto Iteration = Pacing.begin_iteration(false, Audio);
    Pacing.finish_iteration(SDL_GetTicksNS(), false, Iteration.started);

    Settings.fast_forward = false;
    Pacing.update(Settings);
    require(Pacing.core_due(0), "Leaving fast-forward retained its accumulated deadline");
    const auto Now = SDL_GetTicks();
    require(Pacing.menu_deadline(Now, true) <= Now + 33 &&
        Pacing.menu_deadline(Now, false) <= Now + 1000,
        "Menu waits lost their capture cadence or periodic display check");

    SDL_AudioSpec format{SDL_AUDIO_S16, 2, 48000};
    auto* stream = SDL_CreateAudioStream(&format, &format);
    require(stream != nullptr, SDL_GetError());
    AudioOutput callback_audio(stream);
    callback_audio.set_sample_rate(48000);
    std::vector<std::int16_t> samples(48000);
    callback_audio.submit(samples.data(), samples.size() / 2, false);
    Settings.frame_rate = 5;
    Settings.audio = Settings.asynchronous_audio = true;
    Pacing.update(Settings);
    const auto before_callback = Pacing.core_deadline();
    Pacing.finish_core(callback_audio, 0);
    require(std::abs(Pacing.core_deadline() - before_callback - 200000000) < 1,
            "Callback-produced samples deferred the video clock");
    const auto now = SDL_GetTicksNS();
    const auto first_wake = now + 5 * SDL_NS_PER_MS;
    Pacing.finish_iteration(now, false, now, first_wake);
    require(SDL_GetTicksNS() >= first_wake, "Presentation wait returned before the audio deadline");
    callback_audio.set_frequency_ratio(1.1f);
    const auto next_wake = SDL_GetTicksNS() + 5 * SDL_NS_PER_MS;
    const auto audio_iteration = Pacing.begin_iteration(false, callback_audio, next_wake);
    require(audio_iteration.started >= next_wake, "Iteration started before the audio deadline");
    require(audio_iteration.started < Pacing.core_deadline() && !Pacing.core_due(0),
            "Audio wake waited for the next video frame");
    require(SDL_GetAudioStreamFrequencyRatio(stream) == 1.0f,
            "Callback audio received frame-based frequency correction");
    require(!audio_iteration.queued, "Untimed callback pacing sampled the audio queue");

    RunnerPacing timed(Window.get(), Renderer.get(), true);
    timed.update(Settings);
    const auto measured = timed.begin_iteration(false, callback_audio);
    require(measured.queued == 500, "Timing lost the callback audio queue depth");

    Settings.asynchronous_audio = false;
    Settings.frame_rate = 60;
    Pacing.update(Settings);
    callback_audio.reset(false);
    const auto empty = Pacing.begin_iteration(false, callback_audio);
    require(empty.queued == 0, "Empty frame audio queue was not measured");
    callback_audio.submit(samples.data(), samples.size() / 2, false);
    require(callback_audio.ready(60, false, empty.queued), "First readiness check ignored the pacing sample");
    require(!callback_audio.ready(60, false), "Catch-up check missed newly queued samples");
    require(!callback_audio.ready(60, false, 100), "Throttling ended above the queue target");
    const double full_queue = callback_audio.queue_ms();
    require(SDL_ClearAudioStream(stream), SDL_GetError());
    require(callback_audio.ready(60, false, full_queue), "Stale pacing sample blocked a drained queue");
    callback_audio.submit(samples.data(), samples.size() / 2, false);
    require(!callback_audio.ready(60, false), "Refilled queue did not throttle");
    require(callback_audio.ready(60, false, 60), "Throttling did not end at the queue target");
    require(callback_audio.ready(60, true, 500), "Fast-forward was blocked by a queue sample");
}

int main()
{
    try
    {
        require(SDL_Init(SDL_INIT_VIDEO), SDL_GetError());
        test_pacing();
        SDL_Quit();
        std::cout << "Pacing reconfiguration, audio gating, resume, and fast-forward passed\n";
        return 0;
    }
    catch (const std::exception& Error)
    {
        SDL_Quit();
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
