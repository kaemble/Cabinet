#pragma once
#include <cstdint>
#include "wii_controller.h"
#include "aspect_ratio.h"
#include "cursor_mode.h"
#include "shader_settings.h"
#include <SDL3/SDL.h>
#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
#include <optional>
#include <utility>
#include <mutex>
#include "input_bindings.h"

enum class Action
{
    None,
    Save,
    Load,
    Reset,
    Quit,
    RestoreBindings,
    CreateGameConfig,
    ResetGameConfig,
    SwapDisc
};
enum class Page
{
    Game,
    Main,
    Discs,
    Configuration,
    Controls,
    Bindings,
    Hotkeys,
    Video,
    Shaders,
    ShaderParameters,
    ShaderParameterValues,
    Audio,
    Advanced,
    CoreOptions,
    CoreOptionValues,
    Interface,
    Confirm
};
class TextRenderer;

// A chord fires once when both buttons are down and rearms after both release.
// Individual button presses are delivered to gameplay immediately.
struct MenuChord
{
    bool consumed = false;
    struct Result
    {
        bool open = false;
    };
    Result update(bool a, bool b);
    void clear()
    {
        consumed = false;
    }
};

class Frontend
{
public:
    Frontend()
    {
        hotkeys.configure_hotkeys("generic", {});
    }
    ~Frontend();
    Frontend(const Frontend&) = delete;
    Frontend& operator=(const Frontend&) = delete;
    bool discover();
    void event(const SDL_Event& event);
    void update(bool focused, std::uint64_t now);
    // Sample gameplay separately, after pacing waits and before core execution.
    void sample_gameplay(bool focused);
    void draw(SDL_Renderer* renderer, TextRenderer& text, int width, int height);
    bool needs_redraw(std::uint64_t now) const;
    std::uint64_t next_menu_update(std::uint64_t now) const;
    void open_menu();
    void notify(std::string message);
    void resume_with_message(std::string message);
    Action take_action();
    void set_discs(std::vector<std::string> labels, std::optional<unsigned> inserted);
    unsigned requested_disc = 0;
    bool paused() const
    {
        return page != Page::Game;
    }
    bool video_preview() const
    {
        return page == Page::Video || page == Page::Shaders || page == Page::ShaderParameters ||
               page == Page::ShaderParameterValues;
    }
    shaders::Stack shaders;
    bool shaders_supported = true;
    SDL_JoystickID controller_id() const;
    bool request_rumble(bool strong, std::uint16_t strength);
    void stop_rumble();
    bool gyro_available = false;
    bool gyro_enabled() const
    {
        return gyro_on;
    }
    void set_gyro_enabled(bool enabled);
    void request_motion_sensor(bool gyro, bool enabled);
    float motion_sensor_input(unsigned id);
    const std::array<std::int16_t, 16>& gameplay() const
    {
        return game;
    }

    InputBindings bindings;
    InputBindings hotkeys;
    const InputSnapshot& input() const
    {
        return snapshot;
    }

    Page page = Page::Game;
    int selected = 0;
    std::vector<std::string> resolution_values;
    int resolution_index = 0;
    bool resolution_needs_restart = false;
    struct CoreChoice
    {
        std::string key, name, description;
        std::vector<std::string> values, labels;
        int index = 0;
        bool restart_required = true, gliden64_only = false, visible = true;
    };
    std::vector<CoreChoice> core_choices;
    std::vector<CoreChoice> all_core_options;
    std::optional<std::pair<std::string, std::string>> pending_core_option;
    std::vector<int> visible_all_core_options() const;
    CoreChoice* current_core_option();
    const CoreChoice* current_core_option() const;
    std::vector<int> visible_core_choices() const;
    void normalize_core_choices();
    void cycle_core_choice(int index, int direction);
    // Also call this after changing the public option models programmatically.
    void mark_core_settings_changed()
    {
        core_settings_changed = true;
    }
    bool take_core_settings_changed();
    bool vsync = true, vrr = false;
    bool runahead_available = false;
    std::optional<std::pair<int, bool>> failed_runahead_preference;
    bool preemptive_available = false, preemptive = false;
    int runahead_frames = 0;
    std::string runahead_option_key;
    std::array<std::string, 4> runahead_values;
    void cycle_runahead(int direction);
    std::string game_title = "Game";
    int volume = 80;
    int audio_latency_ms = 0;
    int wii_controller = 0;
    int aspect_mode = aspect_ratio::Auto;
    int scaling = 2; // nearest, bilinear, Sharp Bilinear, integer
    bool fullscreen = false, swap_confirm_cancel = false, stick_shortcut = false, home_shortcut = false;
    bool pause_on_focus_loss = true;
    CursorMode cursor_mode = CursorMode::WhileInactive;
    bool confirm_save_states = true;
    bool show_stats = false;
    std::string stats_text;
    bool game_config = false;
    bool rumble_enabled = true;
    int stick_deadzone = 5, trigger_deadzone = 5;
    bool fast_forward = false; // Command-line request.
    bool fast_forward_held = false;
    bool can_save = false, has_save = false;
    std::function<bool()> find_state_slot;

private:
    bool focus_pause_enabled() const
    {
        return pause_on_focus_loss && !fast_forward;
    }

    // Compare visible content rather than invalidating on every input event:
    // mouse motion and held buttons often leave the menu unchanged.
    struct MenuAppearance
    {
        Page page;
        int selected;
        bool controller, swapped, keyboard, capturing, can_save, has_save, game_config;
        Action confirmation;
        std::string title, system, notice, stats, setting_description;
        std::vector<std::string> items, descriptions;
        bool operator==(const MenuAppearance&) const = default;
    };
    MenuAppearance menu_appearance(std::uint64_t now) const;
    std::string_view visible_notice(std::uint64_t now) const
    {
        return now < notice_until ? notice : std::string_view{};
    }
    std::string_view visible_stats() const
    {
        return show_stats ? stats_text : std::string_view{};
    }
    std::optional<MenuAppearance> presented_menu;
    std::string presented_notice, presented_stats;
    struct MouseTarget
    {
        SDL_FRect rect;
        int action;
    };
    std::vector<MouseTarget> mouse_targets;
    Page mouse_page = Page::Game, mouse_press_page = Page::Game;
    SDL_WindowID mouse_window = 0;
    float mouse_scale_x = 1, mouse_scale_y = 1, wheel_remainder = 0;
    int mouse_press = -1, mouse_press_selection = 0;
    int mouse_target(float x, float y) const;
    bool mouse_event(const SDL_Event& event);
    SDL_Gamepad* pad = nullptr;
    std::mutex rumble_mutex;
    bool rumble_supported = false;
    std::array<std::uint16_t, 2> rumble_strength{}, rumble_sent{};
    std::uint64_t rumble_refresh = 0;
    void update_rumble(std::uint64_t now);
    bool gyro_on = false;
    std::mutex motion_mutex;
    std::array<bool, 2> motion_requested{};
    static constexpr std::array<float, 6> neutral_motion{0.0f, 0.0f, -1.0f};
    std::array<float, 6> motion_sample = neutral_motion;
    void sample_motion(bool active);
    std::array<std::int16_t, 16> game{};
    InputSnapshot snapshot;
    bool gameplay_ready = false;
    bool core_settings_changed = true;
    std::string selected_core_option;
    int core_options_selection = 0;
    bool binding_keyboard = false, capturing = false, previous_clear = false;
    bool previous_move = false;
    std::optional<shaders::Stack> shader_move;
    int shader_selection = 0, shader_parameter = 0;
    std::span<const shaders::Parameter> shader_parameters() const;
    void discard_shader_move();
    void toggle_shader();
    void sort_shaders();
    void move_shader();
    std::array<bool, SDL_SCANCODE_COUNT> hotkey_keys{};
    std::array<bool, 2> hotkey_pressed{};
    std::array<std::int16_t, 16> previous_hotkeys{};
    void bind_source(int source);
    std::array<bool, 6> previous{};
    MenuChord chord;
    bool blocked = false;
    int repeat_direction = 0;
    std::uint64_t repeat_at = 0, notice_until = 0;
    std::string notice;
    Action pending = Action::None, confirmation = Action::None;
    std::vector<std::string> disc_labels;
    std::optional<unsigned> inserted_disc;
    int return_selection = 0;
    Page return_page = Page::Main;
    void resume();
    void navigate(int direction);
    void activate();
    void back();
    void adjust(int direction);
    enum class SettingAction
    {
        Fullscreen,
        Scaling,
        Resolution,
        AspectRatio,
        Shaders,
        Vrr,
        Vsync,
        RunAhead,
        CoreChoice,
        MoreCoreOptions,
        WiiController,
        GamepadBindings,
        KeyboardBindings,
        Hotkeys,
        Rumble,
        Gyro,
        StickDeadzone,
        TriggerDeadzone,
        RestoreBindings,
        Back
    };
    struct SettingRow
    {
        SettingAction action;
        std::string label;
        std::string_view description;
        int option_index = 0;
    };
    std::vector<SettingRow> settings_rows() const;
    int setting_row_index(SettingAction action) const;
    void adjust_setting(const SettingRow& row, int direction);
    void confirm(Action action);
    void request_state(Action action);
    std::vector<std::string> rows() const;
    int row_count() const;
    std::string label(SDL_GamepadButton button) const;
};
