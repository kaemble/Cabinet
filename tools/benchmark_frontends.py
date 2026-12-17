#!/usr/bin/env python3
"""Benchmark Cabinet and RetroArch across the representative games in roms/.

Requires Python 3, C/C++ compilers, and graphics probes for the selected APIs
(glxinfo on X11, eglinfo on Wayland, and vulkaninfo for Vulkan).
Each trial uses the same core binary/options across frontends, with fresh saves
and shader caches. Hardware cores use working APIs at 1x and 4x internal
resolution by default; PCEE2 and hakuX-lr use Vulkan only. Select scales from 1x through
12x with --resolution-scale, subject to core/API support. Software cores run at
native resolution with independently selected OpenGL and Vulkan presentation. Cabinet can also
try the SDL GPU renderer with Vulkan. Both frontends run fullscreen. Wii trials
use a Wii Remote with a Nunchuk.
N64 uses GLideN64 for OpenGL and ParaLLEl-RDP for Vulkan.

A shared libretro wrapper skips --warmup-frames calls, then times exactly --frames
retro_run() calls, including intervening frontend work and final presentation
submission. core_calls_per_s is emulation throughput, not unique gameplay FPS or
physical scanout. Startup, warmup and shutdown are excluded; subsequent shader
compilation remains included. The wrapper exits before saves/teardown.

Pass --frontend with a frontend name or Cabinet runner path. Repeat it to compare
frontends in alternating order. Select --core-api, --presentation-api (software
cores), --resolution-scale, --scale, and --rom to narrow the workload. All these
filters except --scale can be repeated.
Use --system gc (repeatable) to select systems, or --prepare-only to inspect the
full matrix, firmware copies, configurations and commands without running games.
All matching games for each selected system are included.
"""

import argparse
import csv
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import statistics
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parents[1]
SYSTEMS = {
    "gb": ("GBC", "gambatte", (".gb", ".gbc", ".dmg")),
    "gba": ("GBA", "mgba", (".gba",)),
    "nes": ("NES", "fceumm", (".nes", ".fds", ".unf", ".unif")),
    "snes": ("SNES", "bsnes", (".sfc", ".smc", ".bs")),
    "md": ("GEN", "picodrive", (".md", ".gen", ".smd")),
    "sms": ("SMS", "picodrive", (".sms",)),
    "gg": ("GG", "picodrive", (".gg",)),
    "pce": ("PCE", "mednafen_pce", (".pce", ".sgx", ".cue", ".chd")),
    "saturn": ("SAT", "mednafen_saturn", (".cue", ".ccd", ".chd", ".toc", ".m3u")),
    "dc": ("DC", "flycast", (".cue", ".gdi", ".chd", ".cdi", ".m3u")),
    "psx": ("PS1", "swanstation", (".pbp", ".cue", ".chd", ".iso", ".img", ".m3u")),
    "ps2": ("PS2", "pcee2", (".cso", ".iso", ".chd", ".zso", ".elf", ".m3u")),
    "psp": ("PSP", "ppsspp", (".cso", ".iso", ".chd", ".pbp", ".elf")),
    "n64": ("N64", "mupen64plus_next", (".z64", ".n64", ".v64")),
    "nds": ("NDS", "melondsds", (".nds", ".ids", ".dsi")),
    "3ds": ("3DS", "azahar", (".3ds", ".cci", ".cxi", ".3dsx")),
    "gc": ("GC", "dolphin", (".iso", ".rvz", ".gcm", ".gcz", ".ciso")),
    "wii": ("Wii", "dolphin", (".wbfs", ".iso", ".rvz", ".gcz", ".ciso")),
    "xbox": ("Xbox", "hakux-lr", (".iso", ".chd")),
}
CORES = {
    "gambatte": {},
    "mgba": {"options": {"mgba_frameskip": "0"}},
    "fceumm": {},
    "bsnes": {"options": {"bsnes_run_ahead_frames": "OFF"}},
    "picodrive": {"options": {"picodrive_frameskip": "disabled"}},
    "mednafen_pce": {},
    "mednafen_saturn": {},
    "flycast": {
        "apis": ("opengl", "vulkan"),
        "resolution": ("reicast_internal_resolution", lambda scale: f"{640 * scale}x{480 * scale}"),
        "options": {"reicast_auto_skip_frame": "disabled", "reicast_frame_skipping": "disabled",
                    "reicast_hle_bios": "enabled"},
    },
    "swanstation": {
        "apis": ("opengl", "vulkan"),
        "api_option": ("swanstation_GPU_Renderer", ("OpenGL", "Vulkan")),
        "resolution": ("swanstation_GPU_ResolutionScale", str),
        "options": {"swanstation_Main_RunaheadFrameCount": "0"},
    },
    "pcee2": {
        "apis": ("vulkan",), "api_option": ("pcsx2_renderer", ("opengl", "vulkan")),
        "resolution": ("pcsx2_upscale_multiplier", str), "assets": ("pcsx2/resources",),
        "options": {"pcsx2_skip_duplicate_frames": "disabled", "pcsx2_ee_cycle_skip": "0",
                    "pcsx2_frame_limiter": "frontend"},
    },
    "ppsspp": {
        "apis": ("opengl", "vulkan"), "api_option": ("ppsspp_backend", ("opengl", "vulkan")),
        "resolution": ("ppsspp_internal_resolution", lambda scale: f"{480 * scale}x{272 * scale}"),
        "assets": ("PPSSPP",),
        "options": {"ppsspp_software_rendering": "disabled", "ppsspp_frameskip": "disabled",
                    "ppsspp_auto_frameskip": "disabled", "ppsspp_frame_duplication": "disabled"},
    },
    "mupen64plus_next": {
        "apis": ("opengl", "vulkan"),
        "api_option": ("mupen64plus-rdp-plugin", ("gliden64", "parallel")),
        "api_resolutions": {
            "opengl": ("mupen64plus-43screensize", lambda scale: f"{320 * scale}x{240 * scale}"),
            "vulkan": ("mupen64plus-parallel-rdp-upscaling", lambda scale: f"{scale}x"),
        },
        "options": {"mupen64plus-rsp-plugin": "parallel", "mupen64plus-EnableNativeResFactor": "0",
                    "mupen64plus-aspect": "4:3"},
    },
    "melondsds": {
        "apis": ("opengl",), "resolution": ("melonds_opengl_resolution", str),
        "options": {"melonds_render_mode": "compute", "melonds_show_bios_warnings": "disabled"},
    },
    "azahar": {
        "apis": ("opengl", "vulkan"), "api_option": ("citra_graphics_api", ("OpenGL", "Vulkan")),
        "resolution": ("citra_resolution_factor", str),
    },
    "dolphin": {
        "apis": ("opengl", "vulkan"), "resolution": ("dolphin_efb_scale", str),
        "assets": ("dolphin-emu",),
        "options": {"dolphin_renderer": "Hardware", "dolphin_emulation_speed": "0.0",
                    "dolphin_vi_skip": "disabled", "dolphin_skip_dupe_frames": "disabled",
                    # Async (Skip Rendering) changes the workload during compilation.
                    "dolphin_shader_compilation_mode": "0", "dolphin_wait_for_shaders": "disabled",
                    "dolphin_save_load_settings": "disabled"},
    },
    "hakux-lr": {
        "apis": ("vulkan",), "resolution": ("hakux_render_scale", str),
        "options": {"hakux_network": "disabled", "hakux_frame_pace": "disabled",
                    "hakux_repeat_frames": "disabled"},
    },
}
BIOS = {
    "psx": ("PS1 *.bin", "scph5501.bin"),
    "saturn": ("SAT *.bin", "sega_101.bin"),
    "ps2": ("PS2 *.bin", "pcsx2/bios/ps2-bios.bin"),
}
FIELDS = [
    "system", "game", "rom", "core", "core_path", "core_sha256", "core_backend",
    "frontend", "api", "frontend_video_api", "resolution_scale", "scale", "repeat", "status", "exit_code",
    "requested_frames", "warmup_core_calls", "core_calls", "measured_s", "core_calls_per_s",
    "video_api", "wall_s", "core_log_level", "core_options_sha256", "log", "command",
]


def checked(command, **kwargs):
    result = subprocess.run(command, capture_output=True, text=True, timeout=120, **kwargs)
    if result.returncode:
        raise RuntimeError(f"{shlex.join(map(str, command))}\n{result.stdout}\n{result.stderr}")
    return result.stdout


def config_text(values):
    for key, value in values.items():
        if not re.fullmatch(r"[-a-zA-Z0-9_]+", key) or any(c in str(value) for c in '\n\r"'):
            raise ValueError(f"Cannot encode config entry: {key!r}={value!r}")
    return "".join(f'{key} = "{value}"\n' for key, value in sorted(values.items()))


def write_config(path, values):
    path.write_text(config_text(values))


def discover_games(args):
    games = []
    for system in args.system or SYSTEMS:
        prefix, core, extensions = SYSTEMS[system]
        if args.core_api and not set(args.core_api).intersection(CORES[core].get("apis", ("software",))):
            continue
        matches = []
        for path in sorted(args.roms_dir.iterdir()):
            if not path.name.casefold().startswith(prefix.casefold() + " "):
                continue
            candidates = sorted(path.rglob("*")) if path.is_dir() else [path]
            matches.extend(p for p in candidates if p.is_file() and p.suffix.lower() in extensions)
        if args.rom:
            matches = [rom for rom in matches if rom.resolve() in args.rom]
            if args.system == [system]:
                matched_paths = {rom.resolve() for rom in matches}
                matches.extend(rom for rom in sorted(set(args.rom) - matched_paths)
                               if rom.is_relative_to(args.roms_dir) and rom.is_file() and
                               rom.suffix.lower() in extensions)
            if not matches:
                continue
        if not matches:
            raise RuntimeError(f"No {prefix} games found in {args.roms_dir}")
        core_path = args.cores_dir / f"{core}_libretro.so"
        if not core_path.is_file():
            raise RuntimeError(f"Missing core: {core_path}")
        for rom in matches:
            if rom.suffix.lower() == ".cue":
                for quoted, plain in re.findall(r'^\s*FILE\s+(?:"([^"]+)"|(\S+))', rom.read_text(), re.M | re.I):
                    if not (rom.parent / (quoted or plain)).is_file():
                        raise RuntimeError(f"Missing disc track: {rom.parent / (quoted or plain)}")
            games.append({"system": system, "core": core, "rom": rom, "core_path": core_path})
    if args.rom and {game["rom"].resolve() for game in games} != set(args.rom):
        raise RuntimeError("Some --rom paths did not match the selected systems and ROM directory")
    return games


def parse_catalog(catalog):
    definitions = {}
    key = None
    for line in catalog.splitlines():
        if line.startswith("Key: "):
            key = line[5:]
            definitions[key] = {"choices": [], "default": None}
        elif key and line.strip().startswith("Default:"):
            definitions[key]["default"] = line.split("Default:", 1)[1].strip()
        elif key and line.startswith("    - "):
            definitions[key]["choices"].append(line[6:].split(" (", 1)[0])
        elif key and line.startswith("  Accepted Values: "):
            definitions[key]["choices"] = line.split(": ", 1)[1].split("|")
    if not definitions or any(not entry["choices"] for entry in definitions.values()):
        raise RuntimeError("Core did not report a complete options table; see core-options-catalog.txt")
    defaults = {}
    for key, entry in definitions.items():
        # NULL defaults select the first value. Normalize invalid default casing
        # here so both frontends receive the same accepted value explicitly.
        default = entry["default"]
        choices = entry["choices"]
        defaults[key] = next((value for value in choices if default and value.casefold() == default.casefold()), choices[0])
    return defaults, {key: entry["choices"] for key, entry in definitions.items()}


def inspect_core(executable, game, artifacts):
    folder = artifacts / "catalogs" / game["core"]
    folder.mkdir(parents=True)
    catalog = checked([str(executable), str(game["core_path"]), "--probe", str(game["rom"])], cwd=folder)
    (folder / "core-options-catalog.txt").write_text(catalog)
    return parse_catalog(catalog)


def benchmark_cases(game, defaults, choices, core_apis=None, presentation_apis=None, scales=None):
    profile = CORES[game["core"]]
    for api in profile.get("apis", ("software",)):
        if core_apis and api not in core_apis:
            continue
        resolution = profile.get("api_resolutions", {}).get(api, profile.get("resolution"))
        api_scales = sorted(scales or (1, 4)) if resolution else (1,)
        for scale in api_scales:
            if scales and scale not in scales:
                continue
            overrides = profile.get("options", {}).copy()
            if game["system"] == "wii":
                overrides["dolphin_wiimote_default_device"] = "nunchuk"
            backend = "compute" if game["core"] == "melondsds" else api
            if "api_option" in profile:
                key, values = profile["api_option"]
                overrides[key] = values[("opengl", "vulkan").index(api)]
                backend = overrides[key]
            if resolution:
                key, format_scale = resolution
                value = format_scale(scale)
                if scales and value not in choices.get(key, []):
                    continue
                overrides[key] = value
            for key, value in overrides.items():
                if value not in choices.get(key, []):
                    raise RuntimeError(f"{game['core']} does not support {key}={value}")
            options = {**defaults, **overrides}
            options_hash = hashlib.sha256(config_text(options).encode()).hexdigest()
            presenters = (presentation_apis or ("opengl", "vulkan")) if api == "software" else (api,)
            for presenter in presenters:
                yield {**game, "game": game["rom"].name, "api": api, "resolution_scale": scale,
                       "core_backend": backend, "core_options": options, "core_options_sha256": options_hash,
                       "frontend_video_api": presenter}


def find_system_dir(required_assets):
    architecture = platform.machine()
    candidates = [ROOT / "cores/system", ROOT / "build/cores" / architecture / "system"]
    candidates.extend(sorted((ROOT / "release/docker" / architecture).glob(
        "*/Cabinet.AppDir/usr/share/cabinet/cores/system")))
    candidates.extend(sorted((ROOT / "release/docker").glob(
        "*/*/Cabinet.AppDir/usr/share/cabinet/cores/system")))
    return next((path for path in candidates if path.is_dir() and
                 all((path / asset).is_dir() for asset in required_assets)), None)


def firmware_sources(args, games):
    result = {}
    for game in games:
        system = game["system"]
        if system not in BIOS:
            continue
        pattern, destination = BIOS[system]
        matches = sorted(args.roms_dir.glob(pattern))
        if len(matches) > 1:
            raise RuntimeError(f"Ambiguous {system} BIOS files: {matches}")
        source = matches[0] if matches else (args.system_dir / destination if args.system_dir else None)
        if not source or not source.is_file():
            raise RuntimeError(f"Missing {system} BIOS: supply {pattern} in roms/ or {destination} in --system-dir")
        result[system] = (source, destination)
    return result


def build_wrapper(args, artifacts):
    folder = artifacts / "timing-core"
    folder.mkdir()
    wrapper = folder / "benchmark_libretro.so"
    checked([args.cxx, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
             *(["-DCABINET_REALTIME"] if getattr(args, "realtime", None) else []),
             "-shared", "-fPIC", "-I", str(ROOT / "third_party/libretro"),
             str(ROOT / "tools/benchmark_core.cpp"), "-o", str(wrapper), "-ldl"])
    return wrapper


def video_driver(environment):
    requested = environment.get("SDL_VIDEO_DRIVER") or environment.get("SDL_VIDEODRIVER")
    if requested:
        return requested
    if environment.get("WAYLAND_DISPLAY") or environment.get("WAYLAND_SOCKET"):
        return "wayland"
    return "x11" if environment.get("DISPLAY") else None


def check_gpu(artifacts, environment, apis):
    driver = video_driver(environment)
    for api in sorted({"vulkan" if api == "vulkan-gpu" else api for api in apis}):
        if api == "vulkan":
            command = ["vulkaninfo", "--summary"]
        elif driver == "x11":
            command = ["glxinfo", "-B"]
        else:
            platform_name = {"wayland": "wayland", "kmsdrm": "gbm"}.get(driver, "surfaceless")
            command = ["eglinfo", "-B", "-p", platform_name]
        if not shutil.which(command[0]):
            raise RuntimeError(f"Install {command[0]} before running (GPU validation is required).")
        info = checked(command, env=environment)
        (artifacts / f"{api}-info.txt").write_text(info)
        if api == "opengl":
            renderer = re.search(r"^OpenGL (?:renderer string|(?:core|compatibility) profile renderer):\s*(.+)",
                                 info, re.M)
            if not renderer or re.search(r"llvmpipe|softpipe|swrast|software", renderer[1], re.I):
                raise RuntimeError("OpenGL is not using a hardware GPU; see opengl-info.txt.")
            print(f"OpenGL: {renderer[1]}", flush=True)
        else:
            gpu_zero = re.search(r"GPU0:\s*(.*?)(?=\nGPU\d+:|\Z)", info, re.S)
            if not gpu_zero or not re.search(r"deviceType\s*=.*(?:INTEGRATED_GPU|DISCRETE_GPU)", gpu_zero[1]):
                raise RuntimeError("Default Vulkan GPU is not a hardware GPU; see vulkan-info.txt.")
            name = re.search(r"deviceName\s*=\s*(.+)", gpu_zero[1])
            print(f"Vulkan: {name[1] if name else 'hardware GPU'}", flush=True)


def prepare_trial(args, artifacts, case, frontend, repeat, executable, wrapper, driver=None):
    game_id = hashlib.sha256(str(case["rom"]).encode()).hexdigest()[:12]
    game_folder = f"{case['rom'].stem[:80]}-{game_id}"
    workload = f"{case['api']}-{case['frontend_video_api']}-{case['resolution_scale']}x"
    profile = artifacts / "trials" / case["system"] / game_folder / workload / f"{repeat}-{frontend}"
    profile.mkdir(parents=True)
    for folder in ("home", "config", "cache", "system", "saves", "states"):
        (profile / folder).mkdir()
    for asset in CORES[case["core"]].get("assets", ()):
        shutil.copytree(args.system_dir / asset, profile / "system" / asset)
    if case["system"] in args.firmware:
        source, destination = args.firmware[case["system"]]
        target = profile / "system" / destination
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
    option_file = profile / "core-options.cfg"
    write_config(option_file, case["core_options"])
    # Preserve the native filename: Cabinet uses it to identify core-specific behavior.
    proxy = profile / f"{case['core']}_libretro.so"
    proxy.symlink_to(wrapper)
    api = case["frontend_video_api"]
    if frontend != "retroarch":
        command = [str(executable), "--core", str(proxy), "--rom", str(case["rom"]),
                   "--system", case["system"], "--data-dir", str(profile),
                   "--system-dir", str(profile / "system"),
                   "--scale", args.scale, "--core-log-level", "warn"]
        if getattr(args, "realtime", None):
            command.extend(["--audio-latency", str(args.audio_latency)])
        else:
            command.extend(["--fast-forward", "--no-vsync", "--no-audio"])
        if case["api"] != "software":
            command.append(f"--{case['api']}")
        for key, value in sorted(case["core_options"].items()):
            command.extend(["--core-option", f"{key}={value}"])
    else:
        config = {
            "config_save_on_exit": "false", "core_options_path": option_file,
            "core_options_directory": profile / "config/core-options",
            "auto_overrides_enable": "false", "auto_remaps_enable": "false",
            "game_specific_options": "false", "input_remap_binds_enable": "false",
            "system_directory": profile / "system", "savefile_directory": profile / "saves",
            "savestate_directory": profile / "states", "savestate_auto_load": "false",
            "savestate_auto_save": "false", "video_driver": "glcore" if api == "opengl" else "vulkan",
            "video_fullscreen": "true", "video_windowed_fullscreen": "true",
            "video_force_aspect": "true", "video_scale_integer": "true" if args.scale == "integer" else "false",
            "video_smooth": "true" if args.scale == "bilinear" else "false",
            "video_shader_enable": "false", "video_threaded": "false",
            "video_vsync": "false", "video_adaptive_vsync": "false",
            "video_swap_interval": "1", "video_black_frame_insertion": "0",
            "video_gpu_index": "0", "video_hard_sync": "false", "video_frame_delay": "0",
            "audio_enable": "false", "audio_sync": "false", "fastforward_ratio": "0.0",
            "fastforward_frameskip": "false", "run_ahead_enabled": "false", "run_ahead_frames": "0",
            "preemptive_frames_enable": "false", "pause_nonactive": "false", "pause_on_disconnect": "false",
            "menu_pause_libretro": "false", "fps_show": "false", "video_font_enable": "false",
            "notification_show_autoconfig": "false", "notification_show_set_initial_disk": "false",
            "rewind_enable": "false", "log_verbosity": "true", "libretro_log_level": "2",
        }
        if getattr(args, "realtime", None):
            config.update(video_vsync="true", audio_enable="true", audio_sync="true",
                          audio_latency=str(args.audio_latency), video_swap_interval="0")
        if driver in ("x11", "wayland"):
            context = "x" if driver == "x11" else "wayland"
            config["video_context_driver"] = context if api == "opengl" else f"vk_{context}"
        if case["system"] == "wii":
            # Dolphin's shared core option supplies the Nunchuk. Connect one
            # RetroPad and leave other ports empty, matching Cabinet's Wii setup.
            config.update({f"input_libretro_device_p{port}": "1" if port == 1 else "0"
                           for port in range(1, 9)})
        config_file = profile / "retroarch.cfg"
        write_config(config_file, config)
        command = [str(executable), "--config", str(config_file), "--verbose",
                   "--libretro", str(proxy), str(case["rom"])]
    return profile, command


def read_measurement(path, args, api):
    measurement = json.loads(path.read_text())
    elapsed = measurement["measured_s"]
    if (measurement["core_calls"] != args.frames or
            measurement["warmup_core_calls"] != args.warmup_frames or measurement["video_api"] != api or
            not isinstance(elapsed, (int, float)) or not math.isfinite(elapsed) or elapsed <= 0):
        raise ValueError("Incomplete measurement, incorrect core call counts, or wrong graphics API")
    return {**measurement, "core_calls_per_s": measurement["core_calls"] / elapsed}


def run_trial(args, profile, command, base_env, row):
    environment = base_env.copy()
    presenter = row["frontend_video_api"]
    if presenter == "vulkan-gpu":
        environment["SDL_GPU_DRIVER"] = "vulkan"
    environment.update(HOME=str(profile / "home"), XDG_CONFIG_HOME=str(profile / "config"),
                       XDG_DATA_HOME=str(profile), XDG_CACHE_HOME=str(profile / "cache"),
                       MESA_SHADER_CACHE_DIR=str(profile / "cache/mesa"),
                       __GL_SHADER_DISK_CACHE_PATH=str(profile / "cache/nvidia"),
                       SDL_RENDER_DRIVER="gpu" if presenter == "vulkan-gpu" else presenter,
                       CABINET_BENCHMARK_CORE=str(row["core_path"]),
                       CABINET_BENCHMARK_WARMUP=str(args.warmup_frames),
                       CABINET_BENCHMARK_FRAMES=str(args.frames),
                       CABINET_BENCHMARK_METRICS=str(profile / "measurement.json"))
    realtime = getattr(args, "realtime", None)
    environment.pop("CABINET_BENCHMARK_RETROARCH_FAST_FORWARD", None)
    if realtime:
        realtime.configure_trial(args, environment, presenter)
    elif row["frontend"] == "retroarch":
        environment["CABINET_BENCHMARK_RETROARCH_FAST_FORWARD"] = "1"
    log_path = profile / "run.log"
    row.update(log=str(log_path), command=shlex.join(command))
    (profile / "environment.json").write_text(json.dumps(
        {key: value for key, value in environment.items()
         if key in ("HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "SDL_RENDER_DRIVER",
                    "SDL_GPU_DRIVER", "MESA_SHADER_CACHE_DIR", "__GL_SHADER_DISK_CACHE_PATH", "SDL_VIDEO_DRIVER",
                    "SDL_VIDEODRIVER", "DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "VK_LOADER_DRIVERS_DISABLE", "DRI_PRIME", "__NV_PRIME_RENDER_OFFLOAD",
                    "__GLX_VENDOR_LIBRARY_NAME", "VK_DRIVER_FILES", "VK_ICD_FILENAMES",
                    "VK_INSTANCE_LAYERS", "VK_ADD_LAYER_PATH", "VK_LAYER_PATH")
         or key.startswith("CABINET_BENCHMARK_")}, indent=2) + "\n")
    if args.prepare_only:
        row["status"] = "prepared"
        return row
    started = time.monotonic()
    with log_path.open("w") as log:
        log.write(f"Command: {shlex.join(command)}\n")
        log.flush()
        with subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, env=environment, cwd=profile) as process:
            try:
                process.wait(timeout=args.timeout)
                row["status"] = "ok" if process.returncode == 0 else "failed"
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                row["status"] = "timeout"
            except BaseException:
                process.kill()
                process.wait()
                raise
        row.update(exit_code=process.returncode, wall_s=time.monotonic() - started)
    log = log_path.read_text(errors="replace")
    if row["status"] == "ok":
        try:
            row.update(read_measurement(profile / "measurement.json", args, row["api"]))
            if realtime:
                row.update(realtime.analyze(profile, row))
        except (OSError, ValueError, KeyError, TypeError) as error:
            if realtime:
                print(f"Invalid measurement in {profile}: {error}", file=sys.stderr)
            row["status"] = "invalid_measurement"
    if re.search(r"(?:Renderer:|Using GPU).*?(?:llvmpipe|lavapipe|softpipe|swrast)", log, re.I):
        row["status"] = "software_renderer"
    if row["status"] != "ok":
        row.pop("core_calls_per_s", None)
    return row


def summarize_results(cases, results):
    frontends = dict.fromkeys(row["frontend"] for row in results)
    for case in cases:
        for frontend in frontends:
            rates = [row["core_calls_per_s"] for row in results if row["system"] == case["system"]
                     and row["rom"] == case["rom"] and row["api"] == case["api"]
                     and row["resolution_scale"] == case["resolution_scale"]
                     and row["frontend_video_api"] == case["frontend_video_api"]
                     and row["frontend"] == frontend and row["status"] == "ok"]
            if rates:
                print(f"{case['system']} {case['rom']} {case['api']} / {case['frontend_video_api']} {case['resolution_scale']}x {frontend}: "
                      f"median {statistics.median(rates):.2f} core calls/s ({len(rates)} successful trials)")


def select_frontends(selectors, runner, retroarch):
    aliases = {"cabinet": runner, "retroarch": retroarch}
    frontends = {}
    for selector in dict.fromkeys(selectors):
        if selector in aliases:
            name, executable = selector, aliases[selector]
        else:
            executable = Path(selector)
            base = executable.name
            name, suffix = base, 2
            while name in frontends or name in aliases:
                name = f"{base}-{suffix}"
                suffix += 1
        executable = executable.resolve()
        if not executable.is_file() or not os.access(executable, os.X_OK):
            raise ValueError(f"Not executable: {executable}")
        frontends[name] = executable
    return frontends


def main(realtime=None):
    parser = argparse.ArgumentParser(description=realtime.__doc__ if realtime else __doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--runner", type=Path, default=ROOT / "build/cabinet-runner")
    parser.add_argument("--retroarch", type=Path, default=ROOT /
                        "references/RetroArch-Linux-x86_64/RetroArch-Linux-x86_64.AppImage")
    parser.add_argument("--cores-dir", type=Path, default=ROOT / "cores")
    parser.add_argument("--roms-dir", type=Path, default=ROOT / "roms")
    parser.add_argument("--system", action="append", choices=SYSTEMS, help="Benchmark only this system (repeatable)")
    parser.add_argument("--frontend", action="append", metavar="NAME_OR_PATH",
                        help="cabinet, retroarch, or a Cabinet runner path (repeatable; default: cabinet and retroarch)")
    parser.add_argument("--core-api", action="append", choices=("software", "opengl", "vulkan"),
                        help="Filter core rendering APIs (repeatable; default: all supported)")
    parser.add_argument("--presentation-api", action="append", choices=("opengl", "vulkan", "vulkan-gpu"),
                        help="Software-core presenters (repeatable; default: opengl and vulkan). "
                             "vulkan-gpu requires Cabinet runners. Hardware cores use their core API.")
    parser.add_argument("--resolution-scale", action="append", type=int, choices=range(1, 13),
                        help="Select internal resolution scales supported by the core/API (repeatable; default: 1 and 4)")
    parser.add_argument("--rom", action="append", type=Path,
                        help="Select a ROM from --roms-dir (repeatable; default: all matching games)")
    parser.add_argument("--scale", choices=("nearest", "bilinear", "sharp-bilinear", "integer"), default="bilinear",
                        help="Presentation scaling (default: bilinear). Sharp bilinear requires Cabinet runners.")
    parser.add_argument("--system-dir", type=Path, help="Firmware/assets root (auto-detected); BIOS files also read from roms/")
    parser.add_argument("--frames", type=int, default=3600, help="Measured retro_run() calls per trial (default: 3600)")
    parser.add_argument("--warmup-frames", type=int, default=600, help="Unmeasured core calls before timing (default: 600)")
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--timeout", type=float, default=600, help="Seconds allowed per trial")
    parser.add_argument("--cc", default="cc", help="C compiler for core-option inspection")
    parser.add_argument("--cxx", default="c++", help="C++17 compiler for the timing wrapper")
    parser.add_argument("--prepare-only", action="store_true", help="Generate profiles/CSV without GPU checks or launching games")
    timestamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    prefix = "realtime" if realtime else "frontends"
    parser.add_argument("--output", type=Path, default=ROOT / f"references/benchmarks/{prefix}-{timestamp}.csv",
                        help=f"CSV path (default: references/benchmarks/{prefix}-<timestamp>.csv)")
    if realtime:
        realtime.add_options(parser)
    args = parser.parse_args()
    args.realtime = realtime
    if (not 1 <= args.frames <= 10000000 or not 0 <= args.warmup_frames <= 10000000 or
            args.repeats < 1 or not math.isfinite(args.timeout) or args.timeout <= 0):
        parser.error("frames must be 1..10000000; warmup-frames 0..10000000; repeats and timeout positive")
    for name in ("system", "core_api", "presentation_api", "resolution_scale"):
        values = getattr(args, name)
        if values:
            setattr(args, name, list(dict.fromkeys(values)))
    selectors = args.frontend or ("cabinet", "retroarch")
    if args.scale == "sharp-bilinear" and "retroarch" in selectors:
        parser.error("--scale sharp-bilinear requires Cabinet runners")
    if "vulkan-gpu" in (args.presentation_api or ()) and "retroarch" in selectors:
        parser.error("--presentation-api vulkan-gpu requires Cabinet runners")
    try:
        frontends = select_frontends(selectors, args.runner, args.retroarch)
    except ValueError as error:
        parser.error(str(error))
    args.rom = [path.resolve() for path in args.rom or []]
    for name in ("cores_dir", "roms_dir", "output"):
        setattr(args, name, getattr(args, name).resolve())
    games = discover_games(args)
    if not games:
        parser.error("No games match the selected systems, ROMs and core APIs")
    required_assets = {asset for game in games for asset in CORES[game["core"]].get("assets", ())}
    args.system_dir = args.system_dir.resolve() if args.system_dir else find_system_dir(required_assets)
    if required_assets and (not args.system_dir or any(not (args.system_dir / asset).is_dir() for asset in required_assets)):
        parser.error(f"Supply --system-dir containing: {', '.join(sorted(required_assets))}")
    args.firmware = firmware_sources(args, games)
    artifacts = args.output.with_suffix(".artifacts")
    if args.output.exists() or artifacts.exists():
        parser.error("Output CSV or artifact directory already exists; choose another --output")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    artifacts.mkdir()
    environment = os.environ.copy()
    environment.pop("CABINET_HOME_CONTROL", None)
    driver = video_driver(environment)
    if driver:
        environment["SDL_VIDEO_DRIVER"] = driver
    disabled = environment.get("VK_LOADER_DRIVERS_DISABLE", "")
    environment["VK_LOADER_DRIVERS_DISABLE"] = ",".join(filter(None, (disabled, "*lvp*")))
    executable = artifacts / "dump-core-options"
    checked([args.cc, "-O2", "-Wall", "-Wextra", "-Werror", str(ROOT / "tools/dump_core_options.c"),
             "-o", str(executable), "-ldl"])
    wrapper = build_wrapper(args, artifacts)
    extra = realtime.prepare(args, games, artifacts, wrapper) if realtime else {}
    catalogs = {}
    cases = []
    for game in games:
        core = game["core"]
        if core not in catalogs:
            catalogs[core] = inspect_core(executable, game, artifacts)
        digest = hashlib.sha256(game["core_path"].read_bytes()).hexdigest()
        cases.extend({**case, "core_sha256": digest} for case in benchmark_cases(
            game, *catalogs[core], args.core_api, args.presentation_api, args.resolution_scale))
    if not cases:
        parser.error("No benchmark cases match the selected games, core APIs and resolution scales")
    if not args.prepare_only:
        check_gpu(artifacts, environment, {case["frontend_video_api"] for case in cases})
    launchers = frontends.copy()
    if "retroarch" in frontends and frontends["retroarch"].suffix == ".AppImage":
        checked([str(frontends["retroarch"]), "--appimage-extract"], cwd=artifacts)
        app_run = artifacts / "squashfs-root/AppRun"
        if not app_run.is_file():
            raise RuntimeError("AppImage extraction did not produce AppRun")
        launchers["retroarch"] = app_run
    (artifacts / "metadata.json").write_text(json.dumps({
        "created_utc": timestamp,
        "frontend_sha256": {name: hashlib.sha256(path.read_bytes()).hexdigest()
                            for name, path in frontends.items()},
        "timing_wrapper_sha256": hashlib.sha256(wrapper.read_bytes()).hexdigest(),
        "measurement": "actual retro_run() calls / monotonic seconds between matching call boundaries, including frontend work and final presentation submission",
        "warmup_core_calls": args.warmup_frames, "measured_core_calls": args.frames,
        "session_end": "wrapper exits after measuring, before teardown or saves",
        "scene": "fresh boot, no input, no save state", "cache": "fresh per trial",
        "frontends": list(frontends), "scale": args.scale, "video_driver": driver,
        "fullscreen": True, "audio": False, "core_log_level": "warn (2)",
        "system_dir": args.system_dir, "firmware": args.firmware,
        "cases": cases, **extra,
    }, default=str, indent=2) + "\n")
    print(f"{len(games)} games, {len(cases)} API/resolution cases, {len(cases) * len(frontends) * args.repeats} trials", flush=True)
    results = []
    with args.output.open("x", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=FIELDS + (realtime.FIELDS if realtime else []))
        writer.writeheader()
        output.flush()
        for repeat in range(1, args.repeats + 1):
            ordered = cases if repeat % 2 else list(reversed(cases))
            frontend_order = list(frontends if repeat % 2 else reversed(frontends))
            for case in ordered:
                for frontend in frontend_order:
                    print(f"{case['system']} {case['rom']} {case['api']} / {case['frontend_video_api']} {case['resolution_scale']}x: {frontend}, trial {repeat}/{args.repeats}", flush=True)
                    profile, command = prepare_trial(args, artifacts, case, frontend, repeat, launchers[frontend],
                                                     wrapper, driver)
                    row = run_trial(args, profile, command, environment, {
                        **{key: value for key, value in case.items() if key in FIELDS},
                        "frontend": frontend, "repeat": repeat, "scale": args.scale, "requested_frames": args.frames,
                        "warmup_core_calls": args.warmup_frames, "core_log_level": "warn (2)",
                    })
                    writer.writerow(row)
                    output.flush()
                    results.append(row)
                    if realtime and row["status"] == "ok":
                        print("  " + realtime.describe(row), flush=True)
                    else:
                        print(f"  {row['status']}; core calls/s: {row.get('core_calls_per_s', '')}", flush=True)
    print(f"CSV: {args.output}\nLogs, options and profiles: {artifacts}")
    if not args.prepare_only:
        (realtime.summarize_results if realtime else summarize_results)(cases, results)
    return int(any(row["status"] not in ("ok", "prepared") for row in results))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"Error: {error}", file=sys.stderr)
        sys.exit(1)
