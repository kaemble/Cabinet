#include "settings_store.h"
#include "app_paths.h"
#include "staged_file.h"
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <initializer_list>
#include <sstream>
#include <type_traits>
#include <variant>

namespace fs = std::filesystem;

namespace
{
enum Scope { Global = 1, Input = 2, Device = 4, Video = 8, Game = 16, Audio = 32 };
struct Setting
{
    const char* key;
    int scopes;
    std::variant<bool RunnerOptions::*, int RunnerOptions::*, CursorMode RunnerOptions::*> field;
    int maximum = 1;
    std::initializer_list<const char*> flags{};

    bool overridden(const RunnerOptions& options) const
    {
        return std::ranges::any_of(flags, [&](const char* flag) { return options.explicit_flags.contains(flag); });
    }

    int get(const RunnerOptions& options) const
    {
        return std::visit([&](auto member) { return static_cast<int>(options.*member); }, field);
    }

    void set(RunnerOptions& options, int value) const
    {
        std::visit([&](auto member)
                   {
                       using Value = std::remove_reference_t<decltype(options.*member)>;
                       options.*member = static_cast<Value>(value);
                   }, field);
    }
};

constexpr Setting settings[]{
    {"volume", Global | Game, &RunnerOptions::volume, 100, {"--volume"}},
    {"audio_latency_ms", Audio | Game, &RunnerOptions::audio_latency_ms, 512, {"--audio-latency"}},
    {"swap_confirm_cancel", Global, &RunnerOptions::swap_confirm_cancel, 1, {"--swap-confirm-cancel"}},
    {"stick_shortcut", Global, &RunnerOptions::stick_shortcut, 1, {"--menu-shortcut"}},
    {"home_shortcut", Global, &RunnerOptions::home_shortcut, 1, {"--menu-shortcut"}},
    {"pause_on_focus_loss", Global, &RunnerOptions::pause_on_focus_loss},
    {"hide_cursor", Global, &RunnerOptions::cursor_mode, static_cast<int>(CursorMode::Count) - 1},
    {"confirm_save_states", Global, &RunnerOptions::confirm_save_states},
    {"show_stats", Global, &RunnerOptions::show_stats},
    {"wii_controller", Device | Game, &RunnerOptions::wii_controller, wii_controller::count - 1},
    {"rumble", Input | Game, &RunnerOptions::rumble},
    {"gyro", Input | Game, &RunnerOptions::gyro},
    {"stick_deadzone", Input | Game, &RunnerOptions::stick_deadzone, 30},
    {"trigger_deadzone", Input | Game, &RunnerOptions::trigger_deadzone, 30},
    {"fullscreen", Video | Game, &RunnerOptions::fullscreen, 1, {"--windowed"}},
    {"aspect_ratio", Video | Game, &RunnerOptions::aspect_mode, aspect_ratio::Count - 1,
     {"--aspect-ratio", "--stretch", "--keep-aspect"}},
    {"scaling", Video | Game, &RunnerOptions::scaling, 3, {"--scale"}},
    {"vsync", Video | Game, &RunnerOptions::vsync, 1, {"--no-vsync"}},
    {"vrr", Video | Game, &RunnerOptions::vrr, 1, {"--vrr"}},
    {"runahead_frames", Video | Game, &RunnerOptions::runahead_frames, 3, {"--runahead-frames"}},
    {"runahead_preemptive", Video | Game, &RunnerOptions::preemptive, 1, {"--runahead-type"}},
};

bool core_option(const std::string& key)
{
    return key == "core_option" || key == "resolution";
}

void read_profile(const fs::path& path, Scope scope, RunnerOptions& options)
{
    std::ifstream input(path);
    for (std::string line; std::getline(input, line);)
    {
        std::istringstream entry(line);
        std::string key;
        entry >> key;
        if ((scope & (Video | Game)) && key == "shader")
        {
            options.shaders.read(entry);
        }
        else if ((scope & (Video | Game)) && core_option(key))
        {
            std::string option, value;
            if ((entry >> std::quoted(option) >> std::quoted(value)) && !options.explicit_core_options.contains(option))
            {
                if (scope == Game)
                {
                    options.core_options[option] = value;
                }
                else
                {
                    options.core_options.try_emplace(option, value);
                }
            }
        }
        else
        {
            for (const auto& setting : settings)
            {
                if ((setting.scopes & scope) && key == setting.key && !setting.overridden(options))
                {
                    std::string token;
                    int value;
                    entry >> std::quoted(token);
                    std::istringstream number(token);
                    if ((number >> value) && (number >> std::ws).eof() && value >= 0 && value <= setting.maximum)
                    {
                        setting.set(options, value);
                    }
                    break;
                }
            }
        }
    }
}

void write_profile(const fs::path& path, Scope scope, const SettingsSnapshot& snapshot,
                   const SettingsSnapshot* baseline, bool copy = false)
{
    const auto& options = snapshot.values;
    std::map<std::string, std::string> updates, core_updates;
    for (const auto& setting : settings)
    {
        if (!(setting.scopes & scope) || (scope == Global && snapshot.game_config && (setting.scopes & Game)))
        {
            continue;
        }
        const auto value = setting.get(options);
        if (!baseline || value != setting.get(baseline->values) || (copy && !setting.overridden(options)))
        {
            updates.emplace(setting.key, std::to_string(value));
        }
    }
    const bool save_shaders = (scope & (Video | Game)) && (copy || !baseline || options.shaders != baseline->values.shaders);
    if (scope & (Video | Game))
    {
        for (const auto& [key, value] : options.core_options)
        {
            if (!baseline || (copy && !options.explicit_core_options.contains(key)))
            {
                core_updates.emplace(key, value);
                continue;
            }
            const auto before = baseline->values.core_options.find(key);
            if (before != baseline->values.core_options.end() && before->second != value)
            {
                core_updates.emplace(key, value);
            }
        }
    }
    if (updates.empty() && core_updates.empty() && !save_shaders)
    {
        return;
    }
    const StagedFile file(path);
    file.write([&](std::ostream& out)
               {
                   if (baseline && !copy)
                   {
                       std::ifstream input(path);
                       for (std::string line; std::getline(input, line);)
                       {
                           std::istringstream entry(line);
                           std::string key, option;
                           entry >> key;
                           if (updates.contains(key) || (save_shaders && key == "shader") ||
                               (core_option(key) && (entry >> std::quoted(option)) && core_updates.contains(option)))
                           {
                               continue;
                           }
                           out << line << '\n';
                       }
                   }
                   for (const auto& [key, value] : updates)
                   {
                       out << key << ' ';
                       if (scope == Input || scope == Device)
                       {
                           out << std::quoted(value);
                       }
                       else
                       {
                           out << value;
                       }
                       out << '\n';
                   }
                   if (save_shaders)
                   {
                       options.shaders.write(out);
                   }
                   for (const auto& [key, value] : core_updates)
                   {
                       out << "core_option " << std::quoted(key) << ' ' << std::quoted(value) << '\n';
                   }
               }, "Cannot save configuration");
    file.commit();
}
}

void settings_store::read_global(RunnerOptions& options)
{
    read_profile(application_config(options.data_dir) / "runner.conf", Global, options);
}

void settings_store::read_system(const std::string& system, RunnerOptions& options)
{
    if (system == "generic")
    {
        return;
    }
    const auto config = application_config(options.data_dir);
    if (system == "wii")
    {
        read_profile(config / "input/wii-device.conf", Device, options);
    }
    read_profile(config / "input" / (system + "-settings.conf"), Input, options);
    read_profile(config / "video" / (system + ".conf"), Video, options);
    read_profile(config / "audio" / (system + ".conf"), Audio, options);
}

void settings_store::read_game(const fs::path& file, RunnerOptions& options)
{
    read_profile(file, Game, options);
}

void settings_store::write_global(const fs::path& config, const SettingsSnapshot& snapshot, const SettingsSnapshot* baseline)
{
    write_profile(config / "runner.conf", Global, snapshot, baseline);
}

void settings_store::write_system(const fs::path& config, const std::string& system, const SettingsSnapshot& snapshot,
                                  const SettingsSnapshot* baseline)
{
    if (system == "generic")
    {
        return;
    }
    write_profile(config / "input" / (system + "-settings.conf"), Input, snapshot, baseline);
    if (system == "wii")
    {
        write_profile(config / "input/wii-device.conf", Device, snapshot, baseline);
    }
    write_profile(config / "video" / (system + ".conf"), Video, snapshot, baseline);
    write_profile(config / "audio" / (system + ".conf"), Audio, snapshot, baseline);
}

void settings_store::write_game(const fs::path& directory, const SettingsSnapshot& snapshot,
                                const SettingsSnapshot* baseline, bool copy)
{
    write_profile(directory / "settings.conf", Game, snapshot, baseline, copy);
}
