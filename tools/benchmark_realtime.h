// Included only in the real-time build of the libretro proxy.
namespace realtime
{
using Tick = long long;

Tick now()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Frame
{
    Tick start = 0, input = 0, video = 0, end = 0, event = 0;
    Tick audio_first = 0, audio_last = 0, audio_total = 0, audio_max = 0, audio_input_to_video = 0;
    size_t audio_single_calls = 0, audio_batch_calls = 0, audio_frames = 0, audio_batch_accepted = 0;
    unsigned images = 0, duplicates = 0, changes = 0;
    double fps = 0;
};

struct Present
{
    Tick start, end;
    int result;
};

std::vector<Frame> samples;
std::vector<Present> presents;
thread_local Frame* active = nullptr;
thread_local bool measuring = false;
thread_local unsigned buttons = 0;
struct Change
{
    Tick when;
    unsigned mask;
};

std::vector<Change> changes;
size_t cursor = 0;
bool timed_input = false;
double fps = 0;
retro_video_refresh_t refresh;
retro_input_state_t read_input;
retro_audio_sample_t submit_audio_sample;
retro_audio_sample_batch_t submit_audio_batch;

void record_audio(Frame& frame, Tick start, Tick end)
{
    const auto elapsed = end - start;
    if (!frame.audio_first)
    {
        frame.audio_first = start;
    }
    frame.audio_last = end;
    frame.audio_total += elapsed;
    frame.audio_max = std::max(frame.audio_max, elapsed);
    if (frame.input)
    {
        const auto from = std::max(start, frame.input);
        const auto to = frame.video ? std::min(end, frame.video) : end;
        frame.audio_input_to_video += std::max<Tick>(0, to - from);
    }
}

void audio_sample(int16_t left, int16_t right)
{
    auto* frame = active;
    const auto start = frame ? now() : 0;
    submit_audio_sample(left, right);
    if (frame)
    {
        record_audio(*frame, start, now());
        ++frame->audio_single_calls;
        ++frame->audio_frames;
    }
}

size_t audio_batch(const int16_t* data, size_t frames)
{
    auto* frame = active;
    const auto start = frame ? now() : 0;
    const auto accepted = submit_audio_batch(data, frames);
    if (frame)
    {
        record_audio(*frame, start, now());
        ++frame->audio_batch_calls;
        frame->audio_frames += frames;
        frame->audio_batch_accepted += accepted;
    }
    return accepted;
}

void video(const void* data, unsigned width, unsigned height, size_t pitch)
{
    if (active)
    {
        if (data)
        {
            if (!active->images)
            {
                active->video = now();
            }
            ++active->images;
        }
        else
        {
            ++active->duplicates;
        }
    }
    refresh(data, width, height, pitch);
}

int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
    auto value = read_input(port, device, index, id);
    const bool pad = !port && device == RETRO_DEVICE_JOYPAD && !index;
    if (!port && active && !active->input && (changes.empty() || pad))
    {
        active->input = now();
        if (timed_input)
        {
            // Latch once per call so per-button reads see a consistent RetroPad.
            while (cursor < changes.size() && samples.front().start + changes[cursor].when <= active->input)
            {
                active->event = samples.front().start + changes[cursor].when;
                ++active->changes;
                buttons = changes[cursor++].mask;
            }
        }
    }
    if (!changes.empty() && pad)
    {
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
        {
            return static_cast<int16_t>(buttons);
        }
        return id < 16 && (buttons & (1u << id));
    }
    return value;
}

void finish(Tick stop)
{
    std::ofstream frames("frames.csv");
    frames << "start_ns,input_ns,video_ns,end_ns,next_ns,images,duplicates,event_ns,changes,target_hz,"
              "audio_first_ns,audio_last_ns,audio_total_ns,audio_max_ns,audio_input_to_video_ns,"
              "audio_single_calls,audio_batch_calls,audio_frames,audio_batch_accepted\n";
    for (size_t i = 0; i < samples.size(); ++i)
    {
        const auto& f = samples[i];
        const auto next = i + 1 < samples.size() ? samples[i + 1].start : stop;
        frames << f.start << ',' << f.input << ',' << f.video << ',' << f.end << ',' << next << ','
               << f.images << ',' << f.duplicates << ',' << f.event << ',' << f.changes << ','
               << std::setprecision(12) << f.fps << ',' << f.audio_first << ',' << f.audio_last << ','
               << f.audio_total << ',' << f.audio_max << ',' << f.audio_input_to_video << ','
               << f.audio_single_calls << ',' << f.audio_batch_calls << ',' << f.audio_frames << ','
               << f.audio_batch_accepted << '\n';
    }
    std::ofstream swaps("presents.csv");
    swaps << "start_ns,end_ns,result\n";
    for (auto p : presents)
    {
        swaps << p.start << ',' << p.end << ',' << p.result << '\n';
    }
    frames.close();
    swaps.close();
    if (!frames || !swaps)
    {
        std::fprintf(stderr, "Failed to save frame traces\n");
        std::_Exit(EXIT_FAILURE);
    }
}

void prepare(size_t frames)
{
    samples.resize(frames);
    presents.reserve(frames * 2);
    if (const auto* path = std::getenv("CABINET_BENCHMARK_INPUT"))
    {
        std::ifstream script(path);
        std::string mode;
        script >> mode;
        timed_input = mode == "time_ms";
        Change change{};
        while (script >> change.when >> change.mask)
        {
            changes.push_back(change);
        }
        if (changes.empty() || !script.eof())
        {
            std::fprintf(stderr, "Invalid input sequence\n");
            std::_Exit(EXIT_FAILURE);
        }
    }
    if (const auto* path = std::getenv("CABINET_BENCHMARK_STATE"))
    {
        std::ifstream stream(path, std::ios::binary);
        std::vector<char> state(std::istreambuf_iterator<char>(stream), {});
        if (state.empty() || !retro_unserialize(state.data(), state.size()))
        {
            std::fprintf(stderr, "Cannot load initial raw core state\n");
            std::_Exit(EXIT_FAILURE);
        }
    }
}

void run(decltype(&retro_run) execute, Tick calls, Tick warmup, Tick start)
{
    if (!timed_input && cursor < changes.size() && changes[cursor].when == calls)
    {
        buttons = changes[cursor++].mask;
    }
    if (calls >= warmup)
    {
        active = &samples[calls - warmup];
        active->fps = fps;
        active->start = start;
        measuring = true;
    }
    execute();
    if (active)
    {
        active->end = now();
        active = nullptr;
    }
}
}
