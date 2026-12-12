#include "runner_settings.h"
#include "runner_session.h"
#include "app_paths.h"
#include <iostream>
#include <string_view>

namespace fs = std::filesystem;

void apply_profile_settings(Frontend& ui, const RunnerOptions& options)
{
    ui.fullscreen = options.fullscreen;
    ui.scaling = options.scaling;
    ui.shaders = options.shaders;
    ui.wii_controller = options.wii_controller;
    ui.aspect_mode = options.aspect_mode;
    ui.volume = options.volume;
    ui.audio_latency_ms = options.audio_latency_ms;
    ui.rumble_enabled = options.rumble;
    ui.set_gyro_enabled(options.gyro);
    ui.stick_deadzone = options.stick_deadzone;
    ui.trigger_deadzone = options.trigger_deadzone;
    ui.vsync = options.vsync;
    ui.vrr = options.vrr;
    ui.runahead_frames = options.runahead_frames;
    ui.preemptive = options.preemptive;
    ui.failed_runahead_preference.reset();
}

void apply_session_settings(Session& session, RunnerOptions& options, const std::filesystem::path& game_config_dir,
                            const std::string& input_system, const char* library_name)
{
    session.frontend.game_config = input_system == "generic" || fs::is_regular_file(game_config_dir / "settings.conf");
    if (session.frontend.game_config)
    {
        settings_store::read_game(game_config_dir / "settings.conf", options);
    }
    session.core_options.values = options.core_options;
    session.core_options.prefer_parallel_rdp = options.hardware_api != HardwareApi::OpenGL;
    if (session.dual_screen)
    {
        session.core_options.runtime_overrides =
            input_system == "nds" ? std::map<std::string, std::string>{{"melonds_screen_layout1", "top-bottom"},
                                                                       {"melonds_number_of_screen_layouts", "1"},
                                                                       {"melonds_screen_gap", "0"},
                                                                       {"melonds_secondary_screen_scale", "100"},
                                                                       {"melonds_touch_mode", "touch"}}
                                  : std::map<std::string, std::string>{{"citra_layout_option", "default"},
                                                                       {"citra_swap_screen", "Top"},
                                                                       {"citra_render_3d", "off"}};
    }
    session.frontend.gyro_available = input_system == "3ds" && library_name && std::string_view(library_name) == "Azahar";
    if (session.frontend.gyro_available)
    {
        // Keep Azahar's libretro motion device attached so the frontend can toggle it live.
        session.core_options.runtime_overrides["citra_enable_motion"] = "enabled";
    }
    apply_profile_settings(session.frontend, options);
    session.frontend.swap_confirm_cancel = options.swap_confirm_cancel;
    try
    {
        const auto input_dir =
            session.frontend.game_config ? game_config_dir / "input" : application_config(options.data_dir) / "input";
        session.frontend.bindings.configure(input_system, input_dir, options.wii_controller);
        session.frontend.hotkeys.configure_hotkeys(input_system, input_dir);
    }
    catch (const std::exception& error)
    {
        // configure leaves the usable defaults in place if a saved file is malformed.
        std::cerr << "Cabinet: " << error.what() << '\n';
        session.frontend.notify("Could not read saved controls; using defaults");
    }
    session.frontend.stick_shortcut = options.stick_shortcut;
    session.frontend.home_shortcut = options.home_shortcut;
    session.frontend.pause_on_focus_loss = options.pause_on_focus_loss;
    session.frontend.cursor_mode = options.cursor_mode;
    session.frontend.confirm_save_states = options.confirm_save_states;
    session.frontend.show_stats = options.show_stats;
    fs::create_directories(session.system_dir);
    fs::create_directories(session.saves.directory);
    if (input_system == "wii")
    {
        session.core_options.values["dolphin_alt_gc_ports_on_wii"] = "disabled";
        // dolphin_ir_mode values are numeric:
        //   "0" = Right Stick (relative)
        //   "1" = Right Stick (absolute)
        //   "2" = Mouse controls pointer, required for RETRO_DEVICE_POINTER IR
        if (!options.explicit_core_options.contains("dolphin_ir_mode"))
        {
            session.core_options.values["dolphin_ir_mode"] = "2";
            session.core_options.values["dolphin_ir_yaw"] = "19";
            session.core_options.values["dolphin_ir_pitch"] = "19";
            session.core_options.values["dolphin_ir_offset"] = "15";
        }
    }
    session.picodrive_input = library_name && std::string_view(library_name) == "PicoDrive" &&
                              (input_system == "md" || input_system == "sms" || input_system == "gg");
    if (input_system == "md" && session.picodrive_input)
    {
        session.core_options.values.try_emplace("picodrive_input1", "6 button pad");
    }
    session.prefer_vulkan = options.prefers_vulkan(library_name ? library_name : "");
}

static void capture_live_preferences(const Frontend& ui, RunnerOptions& values)
{
    values.volume = ui.volume;
    values.audio_latency_ms = ui.audio_latency_ms;
    values.wii_controller = ui.wii_controller;
    values.fullscreen = ui.fullscreen;
    values.aspect_mode = ui.aspect_mode;
    values.scaling = ui.scaling;
    values.shaders = ui.shaders;
    values.vsync = ui.vsync;
    values.vrr = ui.vrr;
    values.runahead_frames = ui.runahead_option_key.empty() ? ui.runahead_frames : 0;
    values.preemptive = values.runahead_frames && ui.preemptive;
    values.swap_confirm_cancel = ui.swap_confirm_cancel;
    values.stick_shortcut = ui.stick_shortcut;
    values.home_shortcut = ui.home_shortcut;
    values.pause_on_focus_loss = ui.pause_on_focus_loss;
    values.cursor_mode = ui.cursor_mode;
    values.confirm_save_states = ui.confirm_save_states;
    values.show_stats = ui.show_stats;
    values.rumble = ui.rumble_enabled;
    values.gyro = ui.gyro_enabled();
    values.stick_deadzone = ui.stick_deadzone;
    values.trigger_deadzone = ui.trigger_deadzone;
}

SettingsSnapshot settings_snapshot(const Session& session)
{
    SettingsSnapshot snapshot;
    const auto& ui = session.frontend;
    capture_live_preferences(ui, snapshot.values);
    if (ui.failed_runahead_preference)
    {
        const auto [frames, preemptive] = *ui.failed_runahead_preference;
        snapshot.values.runahead_frames = frames;
        snapshot.values.preemptive = preemptive;
    }
    snapshot.game_config = ui.game_config;
    snapshot.values.core_options = session.core_options.persistent_values(ui);
    return snapshot;
}

RunnerOptions restart_options(const Session& session, const RunnerOptions& options)
{
    RunnerOptions restart = options;
    capture_live_preferences(session.frontend, restart);
    restart.core_options = session.core_options.values;
    restart.fast_forward = session.frontend.fast_forward;
    restart.show_menu_hint = false;
    restart.paused = false;
    restart.load_state.clear();
    return restart;
}
