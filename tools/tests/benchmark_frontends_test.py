#!/usr/bin/env python3
"""Exercise the shared timing boundary without a display or emulated game."""

import csv
import hashlib
import importlib.util
from contextlib import redirect_stdout
import io
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("benchmark", ROOT / "tools/benchmark_frontends.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)

CORE = r'''
#include "libretro.h"
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

static retro_environment_t environment;

static void register_options()
{
    retro_core_option_v2_definition definitions[2]{};
    definitions[0].key = "test-option";
    definitions[0].values[0].value = "low";
    definitions[0].values[1].value = "high";
    definitions[0].default_value = "high";
    retro_core_options_v2 options{nullptr, definitions};
    environment(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &options);
    std::_Exit(19);
}

void retro_set_environment(retro_environment_t callback)
{
    environment = callback;
    if (const auto* phase = std::getenv("TEST_OPTIONS_PHASE"))
    {
        if (std::strcmp(phase, "environment") == 0)
        {
            register_options();
        }
        return;
    }
    bool fast_forward = false;
    if (!callback(RETRO_ENVIRONMENT_GET_FASTFORWARDING, &fast_forward) || !fast_forward)
    {
        std::_Exit(37);
    }
    retro_hw_render_callback hardware{};
    hardware.context_type = static_cast<retro_hw_context_type>(std::atoi(std::getenv("TEST_CONTEXT")));
    if (hardware.context_type != RETRO_HW_CONTEXT_NONE)
    {
        callback(RETRO_ENVIRONMENT_SET_HW_RENDER, &hardware);
    }
}

void retro_init()
{
    if (std::strcmp(std::getenv("TEST_OPTIONS_PHASE"), "init") == 0)
    {
        register_options();
    }
}

void retro_deinit()
{
    std::_Exit(23);
}

void retro_get_system_info(retro_system_info* info)
{
    *info = {};
}

bool retro_load_game(const retro_game_info* game)
{
    if (!game || game->size != 4 || std::memcmp(game->data, "test", 4) != 0)
    {
        std::_Exit(29);
    }
    register_options();
    return false;
}

void retro_run()
{
    const int file = open(std::getenv("TEST_CORE_TRACE"), O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (file < 0 || write(file, "r", 1) != 1 || close(file) != 0)
    {
        std::_Exit(1);
    }
}
'''

FRONTEND = r'''
import ctypes
import os
from pathlib import Path
import sys
import time

core = ctypes.CDLL(sys.argv[1])
callback_type = ctypes.CFUNCTYPE(ctypes.c_bool, ctypes.c_uint, ctypes.c_void_p)
requested = "CABINET_BENCHMARK_RETROARCH_FAST_FORWARD" in os.environ
pending = fast_forward = False

class FastForward(ctypes.Structure):
    _fields_ = [("ratio", ctypes.c_float), ("enabled", ctypes.c_bool),
                ("notification", ctypes.c_bool), ("inhibit_toggle", ctypes.c_bool)]

@callback_type
def callback(command, data):
    global pending
    if command == 64:  # SET_FASTFORWARDING_OVERRIDE
        override = FastForward.from_address(data)
        pending = override.enabled and override.ratio == 0 and not override.notification and override.inhibit_toggle
    if command == (49 | 0x10000):  # GET_FASTFORWARDING
        ctypes.c_bool.from_address(data).value = fast_forward
    return True

core.retro_set_environment.argtypes = [callback_type]
core.retro_set_environment(callback)
time.sleep(.1)
iteration = 0
while True:
    fast_forward = pending
    if not requested or fast_forward:
        with Path(os.environ["TEST_BOUNDARIES"]).open("a") as output:
            output.write(f"{time.monotonic():.17g}\n")
    core.retro_run()
    if requested and not fast_forward:
        continue
    time.sleep(.04 if iteration < int(os.environ["CABINET_BENCHMARK_WARMUP"]) else .01)
    iteration += 1
'''


class BenchmarkTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temporary.cleanup)
        cls.root = Path(cls.temporary.name)
        cls.wrapper = benchmark.build_wrapper(SimpleNamespace(cxx="c++"), cls.root)
        source = cls.root / "core.cpp"
        source.write_text(CORE)
        cls.core = cls.root / "core.so"
        subprocess.run(["c++", "-std=c++17", "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "third_party/libretro"), str(source), "-o", str(cls.core)], check=True)
        cls.probe = cls.root / "dump-core-options"
        subprocess.run(["cc", "-O2", "-Wall", "-Wextra", "-Werror", str(ROOT / "tools/dump_core_options.c"),
                        "-o", str(cls.probe), "-ldl"], check=True)

    def setUp(self):
        self.profile = Path(tempfile.mkdtemp(dir=self.root))
        self.args = SimpleNamespace(frames=4, warmup_frames=2, timeout=5, prepare_only=False)

    def run_frontend(self, api="opengl", frontend="cabinet", command=None):
        environment = os.environ.copy()
        environment.update(TEST_CORE_TRACE=str(self.profile / "core-trace"),
                           TEST_BOUNDARIES=str(self.profile / "boundaries"),
                           TEST_CONTEXT={"vulkan": "6", "opengl": "3", "software": "0"}[api])
        return benchmark.run_trial(
            self.args, self.profile,
            command or [sys.executable, "-c", FRONTEND, str(self.wrapper)],
            environment, {"frontend": frontend, "api": api, "core_path": self.core,
                          "frontend_video_api": "opengl" if api == "software" else api})

    def assert_measurement(self, row):
        self.assertEqual(row["status"], "ok", row)
        self.assertEqual((self.profile / "core-trace").read_text(),
                         "r" * (self.args.warmup_frames + self.args.frames))
        boundaries = [float(line) for line in (self.profile / "boundaries").read_text().splitlines()]
        self.assertEqual(len(boundaries), self.args.warmup_frames + self.args.frames + 1)
        expected_interval = boundaries[-1] - boundaries[self.args.warmup_frames]
        self.assertAlmostEqual(row["measured_s"], expected_interval, delta=.02)
        self.assertGreaterEqual(row["measured_s"], self.args.frames * .01)
        self.assertGreater(row["wall_s"] - row["measured_s"], .1 + self.args.warmup_frames * .04)
        self.assertEqual(row["core_calls"], self.args.frames)
        self.assertEqual(row["core_calls_per_s"], self.args.frames / row["measured_s"])
        self.assertNotIn("effective_loop_fps", row)

    def test_opengl_interval_excludes_startup_and_warmup_and_includes_final_frontend_work(self):
        self.assert_measurement(self.run_frontend())

    def test_vulkan_uses_the_same_measurement(self):
        self.args.warmup_frames = 0
        self.assert_measurement(self.run_frontend(api="vulkan", frontend="retroarch"))

    def test_retroarch_trial_fails_if_fast_forward_does_not_activate(self):
        host = FRONTEND.replace("fast_forward = pending", "fast_forward = False")
        row = self.run_frontend(frontend="retroarch", command=[sys.executable, "-c", host, str(self.wrapper)])
        self.assertEqual(row["status"], "failed")
        self.assertNotIn("core_calls_per_s", row)
        self.assertFalse((self.profile / "core-trace").exists())
        self.assertIn("RetroArch did not activate benchmark fast-forward", Path(row["log"]).read_text())

    def test_software_core_uses_the_same_measurement(self):
        self.assert_measurement(self.run_frontend(api="software"))

    def test_zero_warmup_and_single_measured_call(self):
        self.args.warmup_frames = 0
        self.args.frames = 1
        self.assert_measurement(self.run_frontend())

    def test_successful_early_exit_is_not_a_valid_measurement(self):
        row = self.run_frontend(command=[sys.executable, "-c", "pass"])
        self.assertEqual(row["status"], "invalid_measurement")
        self.assertNotIn("core_calls_per_s", row)

    def test_failure_and_timeout_do_not_produce_throughput(self):
        row = self.run_frontend(command=[sys.executable, "-c", "raise SystemExit(2)"])
        self.assertEqual(row["status"], "failed")
        self.assertNotIn("core_calls_per_s", row)
        self.args.timeout = .05
        row = self.run_frontend(command=[sys.executable, "-c", "import time; time.sleep(5)"])
        self.assertEqual(row["status"], "timeout")
        self.assertNotIn("core_calls_per_s", row)

    def test_wrong_api_counts_and_nonfinite_timings_are_rejected(self):
        row = self.run_frontend()
        self.assertEqual(row["status"], "ok")
        path = self.profile / "measurement.json"
        original = json.loads(path.read_text())
        for key, value in (("video_api", "vulkan"), ("core_calls", 3), ("warmup_core_calls", 1),
                           ("measured_s", 0), ("measured_s", float("nan")), ("measured_s", float("inf"))):
            with self.subTest(key=key, value=value):
                path.write_text(json.dumps({**original, key: value}))
                with self.assertRaises(ValueError):
                    benchmark.read_measurement(path, self.args, "opengl")

    def test_frontends_share_wrapper_options_and_explicit_warning_log_level(self):
        system = self.profile / "assets"
        (system / "dolphin-emu/Sys").mkdir(parents=True)
        args = SimpleNamespace(system_dir=system, firmware={}, scale="bilinear")
        fixed = benchmark.CORES["dolphin"]["options"]
        for api in ("opengl", "vulkan"):
            for frontend in ("cabinet", "retroarch"):
                case = {"system": "gc", "core": "dolphin", "rom": Path("game.iso"), "api": api,
                        "frontend_video_api": api, "resolution_scale": 4,
                        "core_options": {**fixed, "dolphin_efb_scale": "4"}}
                driver = "x11" if api == "opengl" else "wayland"
                executable = Path("runner" if frontend == "cabinet" else "AppRun")
                profile, command = benchmark.prepare_trial(
                    args, self.profile, case, frontend, 1, executable, self.wrapper, driver)
                self.assertEqual(command[0], str(executable))
                proxy = profile / "dolphin_libretro.so"
                self.assertEqual(proxy.resolve(), self.wrapper)
                if frontend == "cabinet":
                    self.assertEqual(command[command.index("--core") + 1], str(proxy))
                    self.assertEqual(command[command.index("--core-log-level") + 1], "warn")
                    self.assertNotIn("--frames", command)
                    self.assertNotIn("--windowed", command)
                    self.assertNotIn("--window-size", command)
                    actual = dict(command[i + 1].split("=", 1) for i, item in enumerate(command) if item == "--core-option")
                    self.assertEqual(actual, case["core_options"])
                else:
                    self.assertEqual(command[command.index("--libretro") + 1], str(proxy))
                    self.assertNotIn("--max-frames", command)
                    config = (profile / "retroarch.cfg").read_text()
                    self.assertIn('libretro_log_level = "2"', config)
                    self.assertIn('video_fullscreen = "true"', config)
                    self.assertIn('video_windowed_fullscreen = "true"', config)
                    context = "x" if driver == "x11" else "vk_wayland"
                    self.assertIn(f'video_context_driver = "{context}"', config)
                    self.assertNotIn("video_window_width", config)
                    self.assertNotIn("video_window_height", config)
                    self.assertIn(f'core_options_path = "{profile / "core-options.cfg"}"', config)
                options = dict(line.split(" = ", 1) for line in (profile / "core-options.cfg").read_text().splitlines())
                self.assertEqual({key: shlex.split(value)[0] for key, value in options.items()}, case["core_options"])

    def test_probe_exits_after_registration_in_any_initialization_phase(self):
        content = self.profile / "content.nds"
        content.write_bytes(b"test")
        for phase in ("environment", "init", "load"):
            with self.subTest(phase=phase):
                environment = {**os.environ, "TEST_OPTIONS_PHASE": phase}
                result = subprocess.run([str(self.probe), str(self.core), "--probe", str(content)],
                                        env=environment, capture_output=True, text=True, timeout=5, check=True)
                defaults, choices = benchmark.parse_catalog(result.stdout)
                self.assertEqual(defaults, {"test-option": "high"})
                self.assertEqual(choices, {"test-option": ["low", "high"]})

    def test_catalog_handles_pipe_values_missing_defaults_and_default_casing(self):
        defaults, choices = benchmark.parse_catalog('''Key: example-one
  Default: english
  Accepted Values:
    - English (English)
    - Japanese (Japanese)
Key: example_two
  Accepted Values: OFF|1|4
''')
        self.assertEqual(defaults, {"example-one": "English", "example_two": "OFF"})
        self.assertEqual(choices["example_two"], ["OFF", "1", "4"])
        self.assertIn('example-one = "English"', benchmark.config_text(defaults))

    def test_disc_discovery_ignores_bios_and_tracks(self):
        roms = self.profile / "roms"
        cores = self.profile / "cores"
        roms.mkdir()
        cores.mkdir()
        for system, (prefix, core, extensions) in benchmark.SYSTEMS.items():
            (cores / f"{core}_libretro.so").touch()
            if system in ("dc", "saturn"):
                directory = roms / f"{prefix} Game"
                directory.mkdir()
                (directory / "game.cue").write_text('FILE "track.bin" BINARY\n')
                (directory / "track.bin").touch()
            else:
                (roms / f"{prefix} Game{extensions[0]}").touch()
        for prefix in ("PS1", "PS2", "SAT"):
            (roms / f"{prefix} bios.bin").touch()
        args = SimpleNamespace(roms_dir=roms, cores_dir=cores, system=None, rom=[], core_api=None)
        games = benchmark.discover_games(args)
        self.assertEqual(len(games), len(benchmark.SYSTEMS))
        self.assertEqual({game["system"] for game in games}, set(benchmark.SYSTEMS))
        (roms / "DC Game/track.bin").unlink()
        with self.assertRaisesRegex(RuntimeError, "Missing disc track"):
            benchmark.discover_games(args)

    def test_selection_does_not_require_unselected_games_or_cores(self):
        roms = self.profile / "roms"
        cores = self.profile / "cores"
        roms.mkdir()
        cores.mkdir()
        rom = roms / "NES Selected.nes"
        rom.touch()
        (cores / "fceumm_libretro.so").touch()
        args = SimpleNamespace(roms_dir=roms, cores_dir=cores, system=None, rom=[rom], core_api=None)
        self.assertEqual([game["rom"] for game in benchmark.discover_games(args)], [rom])
        args.rom = [roms / "NES Missing.nes"]
        with self.assertRaisesRegex(RuntimeError, "Some --rom paths"):
            benchmark.discover_games(args)
        args.rom = []
        args.system = ["nes", "gc"]
        args.core_api = ["software"]
        self.assertEqual([game["core"] for game in benchmark.discover_games(args)], ["fceumm"])

    def test_explicit_xbox_selection_accepts_an_unprefixed_disc(self):
        rom = self.profile / "Ninja Gaiden Black.iso"
        rom.touch()
        core = self.profile / "hakux-lr_libretro.so"
        core.touch()
        args = SimpleNamespace(roms_dir=self.profile, cores_dir=self.profile, system=["xbox"],
                               rom=[rom], core_api=["vulkan"])
        self.assertEqual(benchmark.discover_games(args),
                         [{"system": "xbox", "core": "hakux-lr", "rom": rom, "core_path": core}])

    def test_n64_backend_and_resolution_are_explicit_for_every_case(self):
        choices = {
            "mupen64plus-rdp-plugin": ["gliden64", "parallel"],
            "mupen64plus-rsp-plugin": ["hle", "parallel"],
            "mupen64plus-EnableNativeResFactor": ["0"], "mupen64plus-aspect": ["4:3"],
            "mupen64plus-43screensize": ["320x240", "960x720", "1280x960", "3840x2880"],
            "mupen64plus-parallel-rdp-upscaling": ["1x", "4x", "8x"],
        }
        defaults = {key: values[0] for key, values in choices.items()}
        game = {"system": "n64", "core": "mupen64plus_next", "rom": Path("game.z64")}
        for scales, expected in (
            (None, [("opengl", 1, "gliden64", "320x240"), ("opengl", 4, "gliden64", "1280x960"),
                    ("vulkan", 1, "parallel", "1x"), ("vulkan", 4, "parallel", "4x")]),
            ([3, 8, 12], [("opengl", 3, "gliden64", "960x720"), ("opengl", 12, "gliden64", "3840x2880"),
                          ("vulkan", 8, "parallel", "8x")]),
        ):
            cases = benchmark.benchmark_cases(game, defaults, choices, scales=scales)
            for case, (api, scale, backend, resolution) in zip(cases, expected, strict=True):
                self.assertEqual((case["api"], case["resolution_scale"], case["core_backend"]), (api, scale, backend))
                key = "mupen64plus-43screensize" if api == "opengl" else "mupen64plus-parallel-rdp-upscaling"
                self.assertEqual(case["core_options"][key], resolution)

    def test_multiple_games_per_system_are_discovered_and_validated(self):
        roms = self.profile / "roms"
        cores = self.profile / "cores"
        roms.mkdir()
        cores.mkdir()
        (cores / "mednafen_saturn_libretro.so").touch()
        for name in ("SAT First", "SAT Second"):
            directory = roms / name
            directory.mkdir()
            (directory / "game.cue").write_text('FILE "track.bin" BINARY\n')
            (directory / "track.bin").touch()
        (roms / "SAT bios.bin").touch()
        args = SimpleNamespace(roms_dir=roms, cores_dir=cores, system=["saturn"], rom=[], core_api=None)
        games = benchmark.discover_games(args)
        self.assertEqual([game["rom"] for game in games],
                         [roms / "SAT First/game.cue", roms / "SAT Second/game.cue"])
        (roms / "SAT Second/track.bin").unlink()
        with self.assertRaisesRegex(RuntimeError, "Missing disc track"):
            benchmark.discover_games(args)

    def test_games_with_identical_filenames_have_isolated_profiles(self):
        args = SimpleNamespace(system_dir=None, firmware={}, scale="bilinear")
        profiles = []
        for directory in ("First", "Second"):
            case = {"system": "nes", "core": "fceumm", "rom": self.profile / directory / "game.nes",
                    "api": "software", "frontend_video_api": "opengl", "resolution_scale": 1,
                    "core_options": {}}
            profile, command = benchmark.prepare_trial(args, self.profile, case, "cabinet", 1,
                                                        Path("runner"), self.wrapper)
            self.assertEqual(command[command.index("--rom") + 1], str(case["rom"]))
            self.assertEqual(command[command.index("--data-dir") + 1], str(profile))
            profiles.append(profile)
        self.assertNotEqual(profiles[0], profiles[1])
        (profiles[0] / "saves/test-save").write_bytes(b"first game")
        self.assertFalse((profiles[1] / "saves/test-save").exists())

    def test_summary_does_not_combine_different_games_from_the_same_system(self):
        cases = [{"system": "nes", "rom": Path(directory) / "game.nes", "api": "software",
                  "resolution_scale": 1, "frontend_video_api": "opengl"} for directory in ("First", "Second")]
        results = [{**case, "frontend": "cabinet", "status": "ok", "core_calls_per_s": rate}
                   for case, rates in zip(cases, ((100, 200), (500, 700)), strict=True) for rate in rates]
        results.append({**cases[0], "frontend": "cabinet", "status": "failed", "core_calls_per_s": 10000})
        results.append({**cases[0], "frontend": "runner-after", "status": "ok", "core_calls_per_s": 250})
        output = io.StringIO()
        with redirect_stdout(output):
            benchmark.summarize_results(cases, results)
        lines = output.getvalue().splitlines()
        self.assertEqual(len(lines), 3)
        self.assertIn("First/game.nes", lines[0])
        self.assertIn("median 150.00 core calls/s (2 successful trials)", lines[0])
        self.assertIn("runner-after: median 250.00 core calls/s (1 successful trials)", lines[1])
        self.assertIn("Second/game.nes", lines[2])
        self.assertIn("median 600.00 core calls/s (2 successful trials)", lines[2])

    def test_cabinet_only_cli_prepares_default_and_opt_in_presenters(self):
        roms = self.profile / "roms"
        cores = self.profile / "cores"
        roms.mkdir()
        cores.mkdir()
        (roms / "NES Game.nes").write_bytes(b"test")
        (cores / "fceumm_libretro.so").symlink_to(self.core)
        command = [sys.executable, str(ROOT / "tools/benchmark_frontends.py"),
                   "--frontend", "cabinet", "--core-api", "software", "--system", "nes",
                   "--runner", sys.executable, "--retroarch", str(self.profile / "missing"),
                   "--roms-dir", str(roms), "--cores-dir", str(cores), "--prepare-only"]
        for explicit in (False, True):
            with self.subTest(explicit=explicit):
                output = self.profile / f"results-{explicit}.csv"
                presenters = ["opengl", "vulkan"]
                extra = []
                if explicit:
                    presenters.append("vulkan-gpu")
                    for presenter in presenters:
                        extra.extend(["--presentation-api", presenter])
                environment = {**os.environ, "TEST_OPTIONS_PHASE": "environment", "SDL_GPU_DRIVER": "other",
                               "WAYLAND_DISPLAY": "wayland-test"}
                for key in ("DISPLAY", "SDL_VIDEO_DRIVER", "SDL_VIDEODRIVER"):
                    environment.pop(key, None)
                subprocess.run(command + extra + ["--output", str(output)], env=environment,
                               capture_output=True, text=True, check=True, timeout=30)
                with output.open() as source:
                    rows = list(csv.DictReader(source))
                self.assertEqual(len(rows), len(presenters) * 3)
                self.assertEqual({row["frontend"] for row in rows}, {"cabinet"})
                self.assertEqual({row["frontend_video_api"] for row in rows}, set(presenters))
                self.assertEqual({row["status"] for row in rows}, {"prepared"})
                self.assertEqual(len({row["core_options_sha256"] for row in rows}), 1)
                for row in rows:
                    profile = Path(row["log"]).parent
                    environment = json.loads((profile / "environment.json").read_text())
                    presenter = row["frontend_video_api"]
                    self.assertEqual(profile.parent.name, f"software-{presenter}-1x")
                    self.assertEqual(environment["SDL_VIDEO_DRIVER"], "wayland")
                    self.assertNotIn("DISPLAY", environment)
                    if presenter == "vulkan-gpu":
                        self.assertEqual(environment["SDL_RENDER_DRIVER"], "gpu")
                        self.assertEqual(environment["SDL_GPU_DRIVER"], "vulkan")
                    else:
                        self.assertEqual(environment["SDL_RENDER_DRIVER"], presenter)

    def test_runner_paths_alternate_and_have_separate_results(self):
        roms = self.profile / "roms"
        cores = self.profile / "cores"
        roms.mkdir()
        cores.mkdir()
        (roms / "NES Game.nes").write_bytes(b"test")
        (cores / "fceumm_libretro.so").symlink_to(self.core)
        before = self.profile / "before build" / "cabinet-runner"
        after = self.profile / "after build" / "cabinet-runner"
        for exit_code, runner in enumerate((before, after), start=1):
            runner.parent.mkdir()
            runner.write_text(f"#!/bin/sh\nexit {exit_code}\n")
            runner.chmod(0o755)
        output = self.profile / "results.csv"
        subprocess.run([sys.executable, str(ROOT / "tools/benchmark_frontends.py"),
                        "--frontend", str(before), "--frontend", str(after), "--system", "nes",
                        "--roms-dir", str(roms), "--cores-dir", str(cores), "--presentation-api", "vulkan-gpu",
                        "--scale", "sharp-bilinear", "--repeats", "2", "--output", str(output), "--prepare-only"],
                       env={**os.environ, "TEST_OPTIONS_PHASE": "environment"},
                       capture_output=True, text=True, check=True, timeout=30)
        with output.open() as source:
            rows = list(csv.DictReader(source))
        self.assertEqual([row["frontend"] for row in rows],
                         ["cabinet-runner", "cabinet-runner-2", "cabinet-runner-2", "cabinet-runner"])
        self.assertEqual([shlex.split(row["command"])[0] for row in rows],
                         [str(runner) for runner in (before, after, after, before)])
        self.assertTrue(all("--core" in shlex.split(row["command"]) for row in rows))
        self.assertEqual({row["scale"] for row in rows}, {"sharp-bilinear"})
        for row in rows:
            command = shlex.split(row["command"])
            self.assertEqual(command[command.index("--scale") + 1], "sharp-bilinear")
        self.assertEqual(len({row["log"] for row in rows}), 4)
        self.assertEqual(len({row["core_options_sha256"] for row in rows}), 1)
        metadata = json.loads((output.with_suffix(".artifacts") / "metadata.json").read_text())
        self.assertEqual(metadata["frontend_sha256"], {
            "cabinet-runner": hashlib.sha256(before.read_bytes()).hexdigest(),
            "cabinet-runner-2": hashlib.sha256(after.read_bytes()).hexdigest(),
        })

    def test_vulkan_gpu_rejects_retroarch(self):
        result = subprocess.run([sys.executable, str(ROOT / "tools/benchmark_frontends.py"),
                                 "--frontend", "retroarch", "--presentation-api", "vulkan-gpu"],
                                capture_output=True, text=True, timeout=5)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires Cabinet runners", result.stderr)

    def test_sharp_bilinear_rejects_retroarch(self):
        for frontend_args in ([], ["--frontend", "retroarch"]):
            with self.subTest(frontend_args=frontend_args):
                result = subprocess.run([sys.executable, str(ROOT / "tools/benchmark_frontends.py"),
                                         "--scale", "sharp-bilinear", *frontend_args],
                                        capture_output=True, text=True, timeout=5)
                self.assertEqual(result.returncode, 2)
                self.assertIn("--scale sharp-bilinear requires Cabinet runners", result.stderr)

    def test_vulkan_gpu_uses_the_vulkan_hardware_check_without_x11(self):
        info = "GPU0:\n    deviceType = PHYSICAL_DEVICE_TYPE_DISCRETE_GPU\n    deviceName = Example GPU\n"
        with (patch.dict(os.environ, clear=True), patch.object(benchmark.shutil, "which", return_value=True),
              patch.object(benchmark, "checked", return_value=info) as checked, redirect_stdout(io.StringIO())):
            benchmark.check_gpu(self.profile, {}, {"vulkan", "vulkan-gpu"})
        checked.assert_called_once_with(["vulkaninfo", "--summary"], env={})
        self.assertEqual((self.profile / "vulkan-info.txt").read_text(), info)

    def test_opengl_probe_uses_selected_window_system_and_rejects_cpu_renderer(self):
        for driver, command, info in (
            ({}, ["eglinfo", "-B", "-p", "wayland"], "OpenGL core profile renderer: Example GPU\n"),
            ({"SDL_VIDEO_DRIVER": "x11"}, ["glxinfo", "-B"], "OpenGL renderer string: Example GPU\n"),
        ):
            with self.subTest(driver=driver):
                environment = {"DISPLAY": ":0", "WAYLAND_DISPLAY": "wayland-test", **driver}
                with (patch.object(benchmark.shutil, "which", return_value=True),
                      patch.object(benchmark, "checked", return_value=info) as checked, redirect_stdout(io.StringIO())):
                    benchmark.check_gpu(self.profile, environment, {"opengl"})
                    checked.assert_called_once_with(command, env=environment)
                    checked.return_value = info.replace("Example GPU", "llvmpipe")
                    with self.assertRaisesRegex(RuntimeError, "OpenGL is not using a hardware GPU"):
                        benchmark.check_gpu(self.profile, environment, {"opengl"})

    def test_software_presenters_keep_identical_core_workloads_and_separate_profiles(self):
        game = {"system": "nes", "core": "fceumm", "rom": Path("game.nes")}
        cases = list(benchmark.benchmark_cases(game, {}, {}))
        self.assertEqual([case["frontend_video_api"] for case in cases], ["opengl", "vulkan"])
        self.assertEqual(cases[0]["core_options_sha256"], cases[1]["core_options_sha256"])
        args = SimpleNamespace(system_dir=None, firmware={}, scale="bilinear")
        profiles = []
        for case in cases:
            profile, command = benchmark.prepare_trial(args, self.profile, case, "cabinet", 1,
                                                        Path("runner"), self.wrapper)
            self.assertNotIn("--opengl", command)
            self.assertNotIn("--vulkan", command)
            profiles.append(profile)
        self.assertNotEqual(*profiles)
        self.assertEqual(list(benchmark.benchmark_cases(game, {}, {}, core_apis=["vulkan"])), [])
        self.assertEqual(list(benchmark.benchmark_cases(game, {}, {}, scales=[4])), [])
        selected = list(benchmark.benchmark_cases(game, {}, {}, presentation_apis=["vulkan"]))
        self.assertEqual(len(selected), 1)
        self.assertEqual(selected[0]["frontend_video_api"], "vulkan")

    def test_summary_keeps_software_presentation_backends_separate(self):
        cases = list(benchmark.benchmark_cases(
            {"system": "nes", "core": "fceumm", "rom": Path("game.nes")}, {}, {},
            presentation_apis=["opengl", "vulkan", "vulkan-gpu"]))
        results = [{**case, "frontend": "cabinet", "status": "ok", "core_calls_per_s": rate}
                   for case, rate in zip(cases, (100, 500, 300), strict=True)]
        output = io.StringIO()
        with redirect_stdout(output):
            benchmark.summarize_results(cases, results)
        lines = output.getvalue().splitlines()
        self.assertEqual(len(lines), 3)
        self.assertIn("software / opengl", lines[0])
        self.assertIn("median 100.00", lines[0])
        self.assertIn("software / vulkan ", lines[1])
        self.assertIn("median 500.00", lines[1])
        self.assertIn("software / vulkan-gpu", lines[2])
        self.assertIn("median 300.00", lines[2])

    def test_bios_is_copied_to_both_frontends_without_modifying_the_source(self):
        roms = self.profile / "roms"
        roms.mkdir()
        source = roms / "PS1 bios.bin"
        source.write_bytes(b"bios fixture")
        args = SimpleNamespace(roms_dir=roms, system_dir=None, scale="bilinear")
        args.firmware = benchmark.firmware_sources(args, [{"system": "psx"}])
        case = {"system": "psx", "core": "swanstation", "rom": roms / "game.pbp", "api": "vulkan",
                "frontend_video_api": "vulkan", "resolution_scale": 1, "core_options": {}}
        for frontend in ("cabinet", "retroarch"):
            profile, _ = benchmark.prepare_trial(args, self.profile, case, frontend, 1, Path("AppRun"), self.wrapper)
            target = profile / "system/scph5501.bin"
            self.assertEqual(target.read_bytes(), source.read_bytes())
            self.assertFalse(target.is_symlink())
        self.assertEqual(source.read_bytes(), b"bios fixture")

    def test_pcee2_only_generates_vulkan_at_both_resolutions(self):
        choices = {
            "pcsx2_renderer": ["opengl", "vulkan"], "pcsx2_upscale_multiplier": ["1", "4"],
            "pcsx2_skip_duplicate_frames": ["enabled", "disabled"], "pcsx2_ee_cycle_skip": ["0"],
            "pcsx2_frame_limiter": ["frontend", "internal"],
        }
        defaults = {key: values[0] for key, values in choices.items()}
        cases = list(benchmark.benchmark_cases({"system": "ps2", "core": "pcee2", "rom": Path("game.cso")},
                                               defaults, choices))
        self.assertEqual([(case["api"], case["resolution_scale"]) for case in cases],
                         [("vulkan", 1), ("vulkan", 4)])
        self.assertTrue(all(case["core_options"]["pcsx2_renderer"] == "vulkan" for case in cases))
        self.assertTrue(all(case["frontend_video_api"] == "vulkan" for case in cases))

    def test_wii_nunchuk_options_and_single_controller_match_both_frontends(self):
        fixed = benchmark.CORES["dolphin"]["options"]
        choices = {key: [value] for key, value in fixed.items()}
        choices.update(dolphin_efb_scale=["1", "4"], dolphin_wiimote_default_device=["frontend", "nunchuk"])
        defaults = {key: values[0] for key, values in choices.items()}
        games = [{"system": system, "core": "dolphin", "rom": Path("game.iso")} for system in ("gc", "wii")]
        gc_cases = list(benchmark.benchmark_cases(games[0], defaults, choices))
        wii_cases = list(benchmark.benchmark_cases(games[1], defaults, choices))
        self.assertTrue(all(case["core_options"]["dolphin_wiimote_default_device"] == "frontend" for case in gc_cases))
        self.assertTrue(all(case["core_options"]["dolphin_wiimote_default_device"] == "nunchuk" for case in wii_cases))
        system = self.profile / "assets"
        (system / "dolphin-emu/Sys").mkdir(parents=True)
        args = SimpleNamespace(system_dir=system, firmware={}, scale="bilinear")
        for case in wii_cases:
            option_files = []
            for frontend in ("cabinet", "retroarch"):
                profile, command = benchmark.prepare_trial(args, self.profile, case, frontend, 1,
                                                            Path(frontend), self.wrapper)
                option_files.append((profile / "core-options.cfg").read_bytes())
                if frontend == "cabinet":
                    self.assertIn("dolphin_wiimote_default_device=nunchuk", command)
                else:
                    config = (profile / "retroarch.cfg").read_text()
                    self.assertIn('input_libretro_device_p1 = "1"', config)
                    for port in range(2, 9):
                        self.assertIn(f'input_libretro_device_p{port} = "0"', config)
            self.assertEqual(option_files[0], option_files[1])


if __name__ == "__main__":
    unittest.main()
