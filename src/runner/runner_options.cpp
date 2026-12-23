#include "runner_options.h"
#include "settings_store.h"
#include "save_storage.h"
#include "system_catalog.h"
#include <set>
#include <charconv>
#include <stdexcept>
#include <string_view>

static int number(const std::string& value, int minimum, int maximum, const std::string& option)
{
    int result = 0;
    auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || result < minimum || result > maximum)
    {
        throw std::runtime_error(option + " requires an integer from " + std::to_string(minimum) + " to " +
                                 std::to_string(maximum));
    }
    return result;
}

bool RunnerOptions::prefers_vulkan(std::string_view core_name) const
{
    if (hardware_api != HardwareApi::Automatic)
    {
        return hardware_api == HardwareApi::Vulkan;
    }
    // Use the core's reported identity so custom filenames and Wii launches
    // select the same default as Home's bundled cores.
    return hdr || core_name == "dolphin-emu" || core_name == "Dolphin" || core_name == "dolphin" ||
           core_name == "Flycast" || core_name == "SwanStation" || core_name == "Mupen64Plus-Next" ||
           core_name == "PCEE2" || core_name == "ARMSX2" || core_name == "hakuX-lr";
}

RunnerOptions parse_runner_options(int argc, char** argv)
{
    RunnerOptions result;
    std::set<std::string> supplied;
    for (int i = 1; i < argc; ++i)
    {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h")
        {
            result.help = true;
            return result;
        }
        if (arg == "--version")
        {
            result.version = true;
            return result;
        }
        supplied.insert(arg);
        if (arg.empty() || arg[0] != '-')
        {
            throw std::runtime_error("Supply game content with --rom PATH: " + arg);
        }
        if (arg == "--show-menu-hint")
        {
            result.show_menu_hint = true;
            continue;
        }
        if (arg == "--allow-filesystem")
        {
            result.allow_filesystem = true;
            continue;
        }
        if (arg == "--allow-network")
        {
            result.allow_network = true;
            continue;
        }
        if (arg == "--skip-exit-confirmation")
        {
            result.skip_exit_confirmation = true;
            continue;
        }
        if (arg == "--paused")
        {
            result.paused = true;
            continue;
        }
        if (arg == "--stretch")
        {
            result.aspect_mode = aspect_ratio::Stretch;
            continue;
        }
        if (arg == "--keep-aspect")
        {
            result.aspect_mode = aspect_ratio::Auto;
            continue;
        }
        if (arg == "--hdr")
        {
            result.hdr = true;
            continue;
        }
        if (arg == "--windowed")
        {
            result.fullscreen = false;
            continue;
        }
        if (arg == "--timing-stats")
        {
            result.timing_stats = true;
            continue;
        }
        if (arg == "--fast-forward")
        {
            result.fast_forward = true;
            continue;
        }
        if (arg == "--force-runahead")
        {
            result.force_runahead = true;
            continue;
        }
        if (arg == "--runahead-stats")
        {
            result.runahead_stats = true;
            continue;
        }
        if (arg == "--dual-screen")
        {
            result.dual_screen = true;
            continue;
        }
        if (arg == "--multi-disc")
        {
            result.multi_disc = true;
            continue;
        }
        if (arg == "--vulkan")
        {
            result.hardware_api = HardwareApi::Vulkan;
            continue;
        }
        if (arg == "--opengl")
        {
            result.hardware_api = HardwareApi::OpenGL;
            continue;
        }
        if (arg == "--no-vsync")
        {
            result.vsync = false;
            continue;
        }
        if (arg == "--vrr")
        {
            result.vrr = true;
            continue;
        }
        if (arg == "--no-audio")
        {
            result.no_audio = true;
            continue;
        }
        if (arg == "--swap-confirm-cancel")
        {
            result.swap_confirm_cancel = true;
            continue;
        }
        const bool takes_value = arg == "--rom" || arg == "--core" || arg == "--data-dir" || arg == "--system-dir" ||
                                 arg == "--save-dir" || arg == "--state-dir" ||
                                 arg == "--state-file" || arg == "--load-state" || arg == "--aspect-ratio" ||
                                 arg == "--save-name" || arg == "--game-id" || arg == "--system" || arg == "--title" ||
                                 arg == "--screenshot" || arg == "--frames" || arg == "--volume" || arg == "--audio-latency" ||
                                 arg == "--window-size" || arg == "--scale" || arg == "--menu-shortcut" ||
                                 arg == "--core-option" || arg == "--core-log-level" ||
                                 arg == "--runahead-type" || arg == "--runahead-frames";
        if (!takes_value)
        {
            throw std::runtime_error("Unknown option: " + arg);
        }
        if (i + 1 >= argc)
        {
            throw std::runtime_error("Missing value for " + arg);
        }
        std::string value = argv[++i];
        if (value.empty())
        {
            throw std::runtime_error("Empty value for " + arg);
        }
        if (arg == "--rom")
        {
            if (!result.rom.empty())
            {
                throw std::runtime_error("Specify exactly one ROM file");
            }
            result.rom = value;
        }
        else if (arg == "--core")
        {
            result.core = value;
        }
        else if (arg == "--core-log-level")
        {
            if (value == "debug")
            {
                result.core_log_level = 0;
            }
            else if (value == "info")
            {
                result.core_log_level = 1;
            }
            else if (value == "warn")
            {
                result.core_log_level = 2;
            }
            else if (value == "error")
            {
                result.core_log_level = 3;
            }
            else if (value == "off")
            {
                result.core_log_level = 4;
            }
            else
            {
                throw std::runtime_error("--core-log-level must be debug, info, warn, error, or off");
            }
        }
        else if (arg == "--data-dir")
        {
            result.data_dir = value;
        }
        else if (arg == "--system-dir")
        {
            result.system_dir = value;
        }
        else if (arg == "--save-dir")
        {
            result.save_dir = value;
        }
        else if (arg == "--state-dir")
        {
            result.state_dir = value;
        }
        else if (arg == "--state-file")
        {
            result.state_file = value;
        }
        else if (arg == "--load-state")
        {
            result.load_state = value;
        }
        else if (arg == "--aspect-ratio")
        {
            result.aspect_mode = aspect_ratio::parse(value);
            if (result.aspect_mode < 0)
            {
                throw std::runtime_error("--aspect-ratio requires auto, 16:9, 4:3, 8:7, or stretch");
            }
        }
        else if (arg == "--save-name")
        {
            if (save_storage::folder_name(value, 200) != value)
            {
                throw std::runtime_error("--save-name must be a safe folder name, at most 200 bytes");
            }
            result.save_name = value;
        }
        else if (arg == "--game-id")
        {
            if (value.empty() || value.size() > 128 ||
                value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                    std::string::npos)
            {
                throw std::runtime_error("--game-id requires 1..128 letters, digits, underscores or hyphens");
            }
            result.game_id = value;
        }
        else if (arg == "--system")
        {
            if (system_index(value) < 0)
            {
                throw std::runtime_error("Unknown --system: " + value + ". See --help.");
            }
            result.system = value;
        }
        else if (arg == "--title")
        {
            result.title = value;
        }
        else if (arg == "--screenshot")
        {
            result.screenshot = value;
        }
        else if (arg == "--frames")
        {
            result.frames = number(value, 1, 10000000, arg);
        }
        else if (arg == "--runahead-type")
        {
            if (value != "single" && value != "preemptive")
            {
                throw std::runtime_error("--runahead-type must be single or preemptive");
            }
            result.preemptive = value == "preemptive";
        }
        else if (arg == "--runahead-frames")
        {
            result.runahead_frames = number(value, 1, 3, arg);
        }
        else if (arg == "--volume")
        {
            result.volume = number(value, 0, 100, arg);
        }
        else if (arg == "--audio-latency")
        {
            result.audio_latency_ms = number(value, 1, 512, arg);
        }
        else if (arg == "--window-size")
        {
            auto x = value.find('x');
            if (x == std::string::npos)
            {
                throw std::runtime_error("--window-size requires WIDTHxHEIGHT");
            }
            result.width = number(value.substr(0, x), 480, 8192, "window width");
            result.height = number(value.substr(x + 1), 420, 8192, "window height");
        }
        else if (arg == "--scale")
        {
            if (value != "nearest" && value != "bilinear" && value != "sharp-bilinear" && value != "integer")
            {
                throw std::runtime_error("--scale must be nearest, bilinear, sharp-bilinear, or integer");
            }
            result.scaling = value == "integer" ? 3 : value == "sharp-bilinear" ? 2 : value == "bilinear" ? 1 : 0;
        }
        else if (arg == "--menu-shortcut")
        {
            if (value != "start-select" && value != "l3-r3" && value != "home")
            {
                throw std::runtime_error("--menu-shortcut must be start-select, l3-r3 or home");
            }
            result.stick_shortcut = value == "l3-r3";
            result.home_shortcut = value == "home";
        }
        else if (arg == "--core-option")
        {
            auto equals = value.find('=');
            if (equals == std::string::npos || !equals || equals + 1 == value.size())
            {
                throw std::runtime_error("--core-option requires KEY=VALUE");
            }
            result.core_options[value.substr(0, equals)] = value.substr(equals + 1);
        }
    }
    if (result.core.empty())
    {
        throw std::runtime_error("--core PATH is required. See cabinet-runner --help.");
    }
    if (!result.screenshot.empty() && !result.frames)
    {
        throw std::runtime_error("--screenshot requires --frames");
    }
    if (!result.state_dir.empty() && !result.state_file.empty())
    {
        throw std::runtime_error("Use either --state-dir or --state-file, not both");
    }
    result.explicit_flags = supplied;
    settings_store::read_global(result);
    for (const auto& [key, value] : result.core_options)
    {
        result.explicit_core_options.insert(key);
    }
    const auto system = result.system.empty() ? infer_system(result.rom, result.core) : result.system;
    settings_store::read_system(system, result);
    return result;
}

void print_runner_help(std::ostream& out)
{
    out << R"(cabinet-runner - standalone libretro game runner

Usage:
  cabinet-runner --core PATH [--rom PATH] [OPTIONS]
  cabinet-runner --internal-core-info PATH

Core and content:
  --internal-core-info PATH
                         Probe the core for ZIP imports with both Linux
                         sandboxes active. Exit 10 for memory content or 11 for
                         cores that require a file path.
  --allow-filesystem     Skip Linux filesystem write restrictions for this launch.
  --allow-network        Skip the Linux network filter for this launch.
  --rom PATH             Optional game file. If omitted, the core must support
                         running without content (retro_load_game(nullptr)).
  --core PATH            Libretro shared library. No core is chosen implicitly.

Storage and firmware:
  --data-dir DIR         Base data directory. Default: ~/.local/share/cabinet/, shared with the home app.
  --system-dir DIR       Firmware/BIOS directory supplied to the core.
                         Default: DATA/system.
  --save-dir DIR         Save root. Default: DATA/saves. Files use SYSTEM/NAME/.
                         Battery RAM and RTC are saved automatically.
                         Playtime is restored from cabinet-game.txt and updated
                         every 15 seconds and on exit.
  --game-id ID           Stable save identity, preserved when the ROM moves.
                         Cabinet supplies a permanent library ID. Standalone callers may
                         supply their own (letters, digits, underscores, hyphens).
                         Default: content hash for memory-loaded ROMs, path hash
                         for cores that open files directly, or core filename for
                         contentless cores. Standalone defaults use Generic/.
  --save-name NAME       Readable folder name, independent of --game-id.
                         Cabinet supplies a persistent name; default: game ID.
  --state-dir DIR        Save-state root. Default: DATA/states. Slots are keyed
                         under SYSTEM/NAME/CORE/ by core content fingerprint.
  --state-file FILE      Use this exact menu save/load slot instead of --state-dir.
                         Existing files are not overwritten without confirmation.
  --load-state FILE      Load a Cabinet state at startup; leaves the save slot
                         unchanged. Requires the matching ROM and core build.
  --core-option K=V      Set a libretro core option before initialization.
                         Repeat for multiple options; the last value wins.
                         Option names and values are core-specific.

Window, video, audio, and input:
  --system ID            )";
    for (std::size_t i = 0; i < systems().size(); ++i)
    {
        if (i != 0)
        {
            out << (i % 10 == 0 ? ",\n                         " : ", ");
        }
        out << systems()[i].id;
    }
    out << R"(.
  --title TEXT           Window title. Default: ROM stem, or core name without content.
  --windowed             Start windowed, overriding this system's saved mode.
  --window-size WxH      Initial window size. Default: 640x576.
                         Width: 480..8192; height: 420..8192.
  --aspect-ratio MODE    auto (default), 16:9, 4:3, 8:7, or stretch.
  --stretch              Stretch the game image to fill the window.
  --keep-aspect          Preserve the game aspect ratio (default); overrides saved aspect ratio.
  --hdr                  Request HDR presentation on compatible Vulkan displays.
  --scale MODE           nearest, bilinear, sharp-bilinear (default), or integer.
                         Overrides this system's saved scaling mode.
  --volume PERCENT       Initial master volume, 0..100. Default: 80.
  --audio-latency MS     Request a playback queue target, 1..512 ms, subject to device and core limits.
  --no-audio             Do not initialize or open an audio device.
  --dual-screen          Present DS/3DS bottom screen in a second resizable window.
                         The main window displays the top screen and menus.
                         Uses a temporary top/bottom core layout; ignored on other systems.
  --multi-disc           Show Select Disc for cores that report multiple discs.
  --vulkan               Prefer Vulkan for hardware cores.
  --opengl               Prefer OpenGL/OpenGL ES. The last API flag wins.
  --no-vsync             Use content-rate timer presentation instead of VSync.
  --vrr                  Pace presentation at content rate for an enabled VRR display.
  --timing-stats         Print frame, render stage and audio timings every five seconds and on exit.
  --fast-forward         Run uncapped with audio muted. Disables VSync, timing waits,
                         and pause on focus loss for this launch.
  --force-runahead       Override core and save-state eligibility for Run-ahead and Preemptive Frames.
                         Requires a core that can save and restore state.
  --runahead-stats       Print frontend run-ahead timings every five seconds and on exit.
  --runahead-type TYPE   single or preemptive. Defaults to the saved type or single.
  --runahead-frames N    Use 1..3 run-ahead frames. Defaults to the saved count or off.
  --core-log-level LEVEL Core messages: debug, info, warn (default), error, off.
  --menu-shortcut MODE   start-select (default), l3-r3 or home. Esc always opens menu.
  --swap-confirm-cancel  Swap the gamepad buttons for menu confirm and cancel.
  --show-menu-hint       Show a startup OSD hint if Start + Select/View is selected.
  --paused               Start in the menu after the first video frame (or after
                         loading --load-state).
  --skip-exit-confirmation
                         Handle SIGINT like SIGTERM and shut down without prompting.

Diagnostics:
  --frames COUNT         Exit after 1..10000000 display-loop iterations. Paused
                         iterations count too; not a count of emulated frames.
  --screenshot FILE.bmp  Write the final window to a BMP. Requires --frames.
                         Overwrites an existing screenshot at that path.
  --help, -h             Print help and exit without opening a window.
  --version              Print the release tag or Git commit and exit.

Examples:
  cabinet-runner --rom "/games/My Game.gbc" --core "/cores/gambatte_libretro.so"
  cabinet-runner --core 2048_libretro.so
  cabinet-runner --rom game.gbc --core core.so --data-dir ./profile --no-audio
  cabinet-runner --rom game.gbc --core core.so --system-dir /firmware
  cabinet-runner --rom game.gbc --core core.so --frames 120 --screenshot ~/.local/share/cabinet/game.bmp

Relative paths are resolved from the working directory. No library database,
home window, external font/icon files, or configuration files are required.
Software video, OpenGL/OpenGL ES, and Vulkan hardware cores are supported.
Dolphin, Flycast, SwanStation, Mupen64Plus-Next, PCEE2, and ARMSX2 prefer
Vulkan by default. Other cores prefer OpenGL. Direct3D is not supported.)";
}
