#include "../src/runner.cpp"
#include "virtual_gamepad.h"
#include <cstring>

static std::uint64_t value = 0;
static unsigned runs = 0, saves = 0, loads = 0, size_queries = 0, displayed = 0;
static bool unavailable = false, fail_save = false, fail_load = false, duplicate = false;

static void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

static void press(Frontend& ui, SDL_Scancode scancode)
{
    SDL_Event event{};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.scancode = scancode;
    ui.event(event);
    event.type = SDL_EVENT_KEY_UP;
    ui.event(event);
}

static void check_input_replay(Session& session)
{
    const unsigned custom_joypad = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0);
    const unsigned button = RETRO_DEVICE_ID_JOYPAD_A;
    const struct Query
    {
        unsigned device, index, id;
        std::int16_t value;
    } queries[]{
        {RETRO_DEVICE_JOYPAD, 0, button, 32767},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK, 1 << button},
        {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, -3000},
        {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, 6000},
        {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, button, 9000},
    };
    InputSnapshot input;
    input.buttons[button] = queries[0].value;
    input.axes[0] = queries[2].value;
    input.axes[3] = queries[3].value;
    input.pressure[button] = queries[4].value;
    session.input.begin_poll(input);
    session.runahead_active = true;
    session.runahead_input.next_frame();
    for (const auto& query : queries)
    {
        require(input_state(0, query.device, query.index, query.id) == query.value, "Retained input changed");
    }
    session.speculative = true;
    require(input_state(0, custom_joypad, 0, button) == 0, "Custom device aliased cached joypad input");
    session.speculative = false;
    require(input_state(0, custom_joypad, 0, button) == queries[0].value, "Retained custom input changed");
    session.input.begin_poll({});
    session.speculative = true;
    for (const auto& query : queries)
    {
        require(input_state(0, query.device, query.index, query.id) == query.value, "Speculative input was resampled");
    }
    require(input_state(0, custom_joypad, 0, button) == queries[0].value, "Custom input was not replayed");
    session.runahead_input.next_frame();
    for (const auto& query : queries)
    {
        require(input_state(0, query.device, query.index, query.id) == 0, "Stale input escaped into a new frame");
    }
    require(input_state(0, custom_joypad, 0, button) == 0, "Stale custom input escaped into a new frame");
    session.speculative = false;
    session.runahead_active = false;
}

static void check_preemptive_frames()
{
    Session session;
    current = &session;
    value = runs = saves = loads = displayed = 0;
    fail_load = fail_save = false;
    session.frontend.runahead_available = session.frontend.preemptive_available = true;
    session.frontend.preemptive = true;
    session.frontend.runahead_frames = 2;
    session.frontend.bindings.configure("nes", {});
    SDL_AudioSpec format{SDL_AUDIO_S16, 2, 48000};
    session.audio = AudioOutput(SDL_CreateAudioStream(&format, &format));
    require(static_cast<bool>(session.audio), SDL_GetError());

    session.core.api.serialize_size = []() -> std::size_t { return sizeof(value); };
    session.core.api.serialize = [](void* data, std::size_t size)
    {
        require(current->runahead.state_operation && size == sizeof(value), "History checkpoint lost state context");
        ++saves;
        std::memcpy(data, &value, size);
        return !fail_save;
    };
    session.core.api.unserialize = [](const void* data, std::size_t size)
    {
        ++loads;
        std::memcpy(&value, data, size);
        return !fail_load;
    };
    session.core.api.run = []
    {
        ++runs;
        input_poll();
        value += input_state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A) ? 10 : 1;
        audio_sample(0, 0);
        if (current->output_enabled)
        {
            ++displayed;
        }
    };

    SDL_VirtualJoystickDesc desc{};
    SDL_INIT_INTERFACE(&desc);
    identify_virtual_gamepad(desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
    const auto id = SDL_AttachVirtualJoystick(&desc);
    require(id != 0, SDL_GetError());
    auto* joystick = SDL_OpenJoystick(id);
    require(joystick, SDL_GetError());
    require(session.frontend.discover(), "Could not select virtual gamepad");
    const auto step = [&](bool pressed)
    {
        require(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_EAST, pressed), SDL_GetError());
        SDL_UpdateJoysticks();
        session.frontend.update(true, SDL_GetTicks());
        session.frontend.sample_gameplay(true);
        run_core_frame(session, true);
    };
    const double audio_before = session.audio.produced_ms();
    for (unsigned frame = 0; frame < 3; ++frame)
    {
        step(false);
    }
    require(value == 3 && runs == 3 && saves == 3 && loads == 0, "Steady input triggered history replay");
    step(true);
    require(value == 31 && runs == 6 && saves == 5 && loads == 1,
            "Changed input did not replay two frames from the oldest state");
    step(true);
    require(value == 41 && runs == 7 && loads == 1, "Held input triggered another replay");
    step(false);
    require(value == 24 && runs == 10 && saves == 8 && loads == 2, "Release did not use the rebuilt ring");
    require(displayed == 6 && std::abs(session.audio.produced_ms() - audio_before - 6000.0 / 44100) < .0001,
            "Replay leaked audio or video");
    session.runahead.clear_history();
    step(true);
    require(value == 34 && loads == 2, "Cleared history allowed rollback");
    step(true);
    fail_save = true;
    step(false);
    fail_save = false;
    require(value == 27 && loads == 3 && !session.frontend.preemptive && session.frontend.runahead_frames == 0,
            "Failed checkpoint interrupted replay or left the mode enabled");
    SDL_CloseJoystick(joystick);
    SDL_DetachVirtualJoystick(id);
    current = nullptr;
}

int main()
{
    try
    {
        isolate_virtual_gamepads();
        require(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD), SDL_GetError());
        {
            Session session;
            current = &session;
            check_input_replay(session);
            session.window = SDL_CreateWindow("Run-ahead test", 64, 64, SDL_WINDOW_HIDDEN);
            require(session.window, SDL_GetError());
            session.renderer = SDL_CreateRenderer(session.window, nullptr);
            require(session.renderer, SDL_GetError());
            session.format = SDL_PIXELFORMAT_XRGB8888;
            SDL_AudioSpec format{SDL_AUDIO_S16, 2, 48000};
            session.audio = AudioOutput(SDL_CreateAudioStream(&format, &format));
            require(static_cast<bool>(session.audio), SDL_GetError());
            session.frontend.runahead_available = true;
            session.core.api.serialize_size = []() -> std::size_t
            {
                require(current->runahead.state_operation, "State sizing lost run-ahead context");
                ++size_queries;
                return unavailable ? 0 : sizeof(value);
            };
            session.core.api.serialize = [](void* data, std::size_t size)
            {
                require(current->runahead.state_operation && size == sizeof(value), "Wrong snapshot context or size");
                ++saves;
                std::memcpy(data, &value, size);
                return !fail_save;
            };
            session.core.api.unserialize = [](const void* data, std::size_t size)
            {
                require(current->runahead.state_operation, "Rollback lost run-ahead context");
                ++loads;
                if (fail_load)
                {
                    return false;
                }
                std::memcpy(&value, data, size);
                // A core may redraw and emit audio while loading a state.
                const std::uint32_t pixel = 0;
                video(&pixel, 1, 1, sizeof(pixel));
                const std::int16_t samples[]{0, 0};
                audio_batch(samples, 1);
                return true;
            };
            session.core.api.run = []
            {
                int av = -1;
                require(environment(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av), "Missing output flags");
                require(av == (current->output_enabled ? RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO : 0),
                        "Hidden frame requested audio or video");
                ++runs;
                ++value;
                input_poll();
                const auto input = input_state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A);
                if (current->speculative)
                {
                    require(input == 0, "Speculative execution polled changed input");
                    retro_variable option{"fixture", "changed"};
                    environment(RETRO_ENVIRONMENT_SET_VARIABLE, &option);
                    require(current->core_options.values.at("fixture") == "retained", "Speculative option escaped");
                }
                else
                {
                    // Simulate a changed input source after the retained poll.
                    InputSnapshot changed;
                    changed.buttons[RETRO_DEVICE_ID_JOYPAD_A] = 32767;
                    current->input.begin_poll(changed);
                }
                const std::uint32_t pixel = static_cast<std::uint32_t>(value);
                video(duplicate && current->speculative ? nullptr : &pixel, 1, 1, sizeof(pixel));
                audio_sample(0, 0);
                if (current->output_enabled)
                {
                    displayed = pixel;
                }
            };
            session.core_options.values["fixture"] = "retained";
            auto blue_pixel = [&]
            {
                require(SDL_RenderTexture(session.renderer, session.texture, nullptr, nullptr), SDL_GetError());
                auto* pixels = SDL_RenderReadPixels(session.renderer, nullptr);
                require(pixels, SDL_GetError());
                std::uint8_t red, green, blue, alpha;
                const bool read = SDL_ReadSurfacePixel(pixels, 0, 0, &red, &green, &blue, &alpha);
                SDL_DestroySurface(pixels);
                require(read, SDL_GetError());
                return blue;
            };
            for (int ahead = 0; ahead <= 3; ++ahead)
            {
                value = runs = saves = loads = displayed = 0;
                session.frames = 0;
                session.frontend.runahead_frames = ahead;
                const auto audio_before = session.audio.produced_ms();
                for (unsigned frame = 0; frame < 10; ++frame)
                {
                    run_core_frame(session, true);
                }
                require(value == 10, "Speculation changed retained progression");
                require(runs == 10u * (ahead + 1), "Wrong speculative frame count");
                require(displayed == 10u + ahead && blue_pixel() == 10u + ahead,
                        "Wrong predicted frame selected or rollback overwrote video");
                require(saves == (ahead ? 10u : 0u) && loads == saves, "Wrong snapshot/rollback count");
                require(session.frames == 10, "Speculative frames inflated video statistics");
                require(std::abs(session.audio.produced_ms() - audio_before - 10000.0 / 44100) < .0001,
                        "Speculative audio leaked or retained audio was dropped");
                require(!session.speculative && session.output_enabled && !session.runahead.state_operation,
                        "Execution flags escaped the frame");
            }
            require(size_queries == 1, "Fixed-size run-ahead repeatedly queried the core");
            session.serialization_quirks = RETRO_SERIALIZATION_QUIRK_CORE_VARIABLE_SIZE;
            run_core_frame(session, true);
            require(size_queries == 2, "Variable-size snapshot reused a cached size");
            session.serialization_quirks = 0;
            session.frontend.runahead_available = false;
            const auto before_unsupported = runs;
            run_core_frame(session, true);
            require(runs == before_unsupported + 1, "Unsupported metadata allowed speculative execution");
            session.frontend.runahead_available = true;
            session.serialization_quirks = RETRO_SERIALIZATION_QUIRK_INCOMPLETE;
            const auto before_quirk = runs;
            run_core_frame(session, true);
            require(runs == before_quirk + 1, "Incomplete states allowed run-ahead");
            session.force_runahead = true;
            const auto before_override = loads;
            run_core_frame(session, true);
            require(loads == before_override + 1, "Override did not attempt rollback with incomplete states");
            session.force_runahead = false;
            session.serialization_quirks = 0;
            session.frontend.runahead_option_key = "bsnes_run_ahead_frames";
            const auto before_alias = runs;
            run_core_frame(session, true);
            require(runs == before_alias + 1, "Native alias stacked frontend run-ahead");
            session.frontend.runahead_option_key.clear();
            duplicate = true;
            const auto before = value;
            const auto previous_pixel = blue_pixel();
            run_core_frame(session, true);
            require(value == before + 1 && blue_pixel() == previous_pixel,
                    "Duplicate prediction lost the previous visible image");
            duplicate = false;
            session.fast_forward = true;
            const auto before_fast = runs;
            run_core_frame(session, true);
            require(runs == before_fast + 1, "Fast-forward still ran speculative frames");
            session.fast_forward = false;
            session.runahead = RunAhead{};
            unavailable = true;
            const auto before_startup = runs;
            run_core_frame(session, true);
            require(runs == before_startup + 1 && !session.runahead.failed, "Unavailable startup state was fatal");
            unavailable = false;
            fail_save = true;
            const auto before_failed_save = value;
            const auto requested = session.frontend.runahead_frames;
            run_core_frame(session, true);
            require(value == before_failed_save + 1 && session.frontend.runahead_frames == 0,
                    "Failed save did not safely disable run-ahead");
            require(settings_snapshot(session).values.runahead_frames == requested,
                    "Runtime run-ahead failure changed the saved preference");
            fail_save = false;
            run_core_frame(session, true);
            session.frontend.runahead_frames = 1;
            fail_load = true;
            session.saves.battery_ready = true;
            bool rejected = false;
            try
            {
                run_core_frame(session, true);
            }
            catch (const StateRecoveryError&)
            {
                rejected = true;
            }
            require(rejected && !session.saves.battery_ready, "Failed rollback could persist speculative saves");
            require(!session.speculative && session.output_enabled, "Failed rollback leaked callback modes");
        }
        check_preemptive_frames();
        for (const auto name : {"gambatte", "mgba", "fceumm", "mednafen_pce", "mednafen_saturn", "picodrive"})
        {
            require(deterministic_core(std::string(name) + "_libretro.so"), "Deterministic metadata missing");
        }
        for (const auto name : {"bsnes", "swanstation", "blastem", "melondsds", "dolphin", "custom"})
        {
            require(!deterministic_core(std::string(name) + "_libretro.so"), "Unsupported core enabled frontend run-ahead");
        }
        Frontend ui;
        ui.runahead_available = true;
        ui.page = Page::Advanced;
        ui.selected = 2;
        require(ui.runahead_frames == 0, "Run-ahead must default to off");
        for (int expected : {1, 2, 3, 0})
        {
            press(ui, SDL_SCANCODE_RIGHT);
            require(ui.runahead_frames == expected, "Run-ahead menu did not cycle off through three frames");
        }
        press(ui, SDL_SCANCODE_LEFT);
        require(ui.runahead_frames == 3, "Run-ahead reverse cycling failed");
        press(ui, SDL_SCANCODE_DOWN);
        press(ui, SDL_SCANCODE_RETURN);
        require(ui.page == Page::CoreOptions, "Run-ahead displaced More Core options incorrectly");
        press(ui, SDL_SCANCODE_ESCAPE);
        require(ui.page == Page::Advanced && ui.selected == 3, "Back lost the Advanced selection");
        ui.preemptive_available = true;
        ui.cycle_runahead(1);
        require(ui.preemptive && ui.runahead_frames == 1, "Menu did not switch from run-ahead to Preemptive Frames");
        ui.cycle_runahead(-1);
        require(!ui.preemptive && ui.runahead_frames == 3, "Menu did not switch back to run-ahead");
        SDL_Quit();
        std::cout << "Run-ahead progression, callbacks, failures, eligibility and navigation passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
