"""Paced benchmark tests without a window, device or ROM."""
import csv
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import benchmark_realtime as realtime
import benchmark_frontends as bench


class RealtimeTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def test_frame_and_wall_clock_input(self):
        script = self.root / "inputs.csv"
        script.write_text("frame,buttons\n0,START+A\n2,\n")
        self.assertEqual(realtime.input_sequence(script, 3), ("frame", [(0, 264), (2, 0)]))
        with self.assertRaises(ValueError):
            realtime.input_sequence(script, 2)
        script.write_text("time_ms,buttons\n5,RIGHT\n15,\n")
        self.assertEqual(realtime.input_sequence(script, 3), ("time_ms", [(5000000, 128), (15000000, 0)]))

    def test_profiles(self):
        args = SimpleNamespace(realtime=realtime, runner="runner", scale="bilinear", firmware={}, audio_latency=48)
        wrapper = self.root / "proxy.so"
        case = dict(system="gb", core="gambatte", rom=Path("test.gb"), core_options={},
                    api="software", frontend_video_api="vulkan", resolution_scale=1)
        _, cmd = bench.prepare_trial(args, self.root, case, "cabinet", 1, None, wrapper)
        self.assertFalse({"--fast-forward", "--no-audio", "--no-vsync"}.intersection(cmd))
        self.assertEqual(cmd[cmd.index("--audio-latency") + 1], "48")
        profile, _ = bench.prepare_trial(args, self.root, case, "retroarch", 1, "retroarch", wrapper)
        config = (profile / "retroarch.cfg").read_text()
        for key in ("audio_enable", "audio_sync", "video_vsync"):
            self.assertIn(f'{key} = "true"', config)
        self.assertIn('audio_latency = "48"', config)

    def test_pacing_and_unambiguous_latency(self):
        (self.root / "frames.csv").write_text(
            "start_ns,input_ns,video_ns,end_ns,next_ns,images,duplicates,event_ns,changes,target_hz,"
            "audio_first_ns,audio_last_ns,audio_total_ns,audio_max_ns,audio_input_to_video_ns,"
            "audio_single_calls,audio_batch_calls,audio_frames,audio_batch_accepted\n"
            "1000000,2000000,4000000,5000000,11000000,1,0,1500000,1,100,2100000,4800000,1500000,1000000,1000000,1,1,5,3\n"
            "11000000,12000000,0,13000000,31000000,0,1,0,0,100,0,0,0,0,0,0,0,0,0\n"
            "31000000,35000000,34000000,36000000,41000000,1,0,0,0,100,0,0,0,0,0,0,0,0,0\n")
        path = self.root / "presents.csv"
        path.write_text("start_ns,end_ns,result\n6000000,7000000,0\n37000000,38000000,0\n")
        row = dict(core_calls=3, frontend_video_api="vulkan", measured_s=.04)
        result = realtime.analyze(self.root, row)
        self.assertEqual(result["frame_p50_ms"], 10)
        self.assertEqual(result["frame_p99_ms"], 19.8)
        self.assertEqual(result["long_frames"], 1)
        self.assertEqual(result["duplicates"], 1)
        self.assertEqual(result["speed_pct"], 75)
        self.assertEqual(result["input_to_video_samples"], 1)
        self.assertEqual(result["input_to_video_mean_ms"], 2)
        self.assertEqual(result["input_to_present_mean_ms"], 4)
        self.assertEqual(result["event_to_present_p95_ms"], 4.5)
        self.assertEqual(result["present_p99_ms"], 31)
        self.assertEqual(result["video_p50_ms"], 30)
        self.assertEqual(result["audio_samples"], 3)
        self.assertEqual(result["audio_active_runs"], 1)
        self.assertEqual(result["audio_mean_ms"], 0.5)
        self.assertEqual(result["audio_longest_callback_max_ms"], 1)
        self.assertEqual(result["audio_frames"], 5)
        self.assertEqual(result["audio_batch_accepted"], 3)
        self.assertEqual(result["audio_input_to_video_mean_ms"], 1)
        self.assertEqual(result["input_to_video_excluding_audio_mean_ms"], 1)
        path.write_text("start_ns,end_ns,result\n")
        with self.assertRaises(ValueError):
            realtime.analyze(self.root, row)
        row["frontend_video_api"] = "opengl"
        self.assertNotIn("present_p99_ms", realtime.analyze(self.root, row))

    def test_proxy_timing_input_and_state(self):
        args = SimpleNamespace(cxx="c++", realtime=realtime)
        wrapper = bench.build_wrapper(args, self.root)
        source = self.root / "fixture.cpp"
        source.write_text(r'''
#include "libretro.h"
#include <cstdlib>
static retro_video_refresh_t video;
static retro_input_state_t input;
static retro_audio_sample_t audio_sample;
static retro_audio_sample_batch_t audio_batch;
static int n;
void retro_set_environment(retro_environment_t cb) {
    bool fast = true;
    if (!cb(RETRO_ENVIRONMENT_GET_FASTFORWARDING, &fast) || fast) std::_Exit(10);
}
void retro_set_video_refresh(retro_video_refresh_t cb) { video = cb; }
void retro_set_input_state(retro_input_state_t cb) { input = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { audio_sample = cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch = cb; }
void retro_get_system_av_info(retro_system_av_info* av) { av->timing.fps = 60; }
bool retro_unserialize(const void* data, size_t size) {
    if (size != 1) return false;
    n = *static_cast<const char*>(data);
    return true;
}
void retro_run() {
    auto mask = input(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
    if (mask != (n == 2 ? 256 : 0)) std::_Exit(11);
    int16_t stereo[8]{1, -2};
    if (audio_batch(stereo, 4) != 3) std::_Exit(12);
    video(&n, 1, 1, 4);
    audio_sample(3, -4);
    ++n;
}
''')
        core = self.root / "core.so"
        subprocess.run(["c++", "-shared", "-fPIC", "-I", bench.ROOT / "third_party/libretro",
                        source, "-o", core], check=True)
        host = self.root / "host.cpp"
        host.write_text(r'''
#include "libretro.h"
#include <cstdlib>
int main() {
    retro_set_environment([](unsigned, void* out) { *static_cast<bool*>(out) = false; return true; });
    retro_set_video_refresh([](const void*, unsigned, unsigned, size_t) {});
    retro_set_input_state([](unsigned, unsigned, unsigned, unsigned) -> int16_t { return 42; });
    retro_set_audio_sample([](int16_t left, int16_t right) {
        if (left != 3 || right != -4) std::_Exit(13);
    });
    retro_set_audio_sample_batch([](const int16_t* data, size_t frames) -> size_t {
        if (data[0] != 1 || data[1] != -2 || frames != 4) std::_Exit(14);
        return 3;
    });
    retro_system_av_info av{};
    retro_get_system_av_info(&av);
    for (int i = 0; i < 5; ++i) retro_run();
    return 1;
}
''')
        subprocess.run(["c++", "-I", bench.ROOT / "third_party/libretro", host, wrapper,
                        "-o", self.root / "host"], check=True)
        (self.root / "state").write_bytes(b"\x01")
        (self.root / "buttons").write_text("frame\n1 256\n2 0\n")
        env = dict(os.environ, CABINET_BENCHMARK_CORE=str(core), CABINET_BENCHMARK_STATE="state",
                   CABINET_BENCHMARK_WARMUP="1", CABINET_BENCHMARK_FRAMES="3",
                   CABINET_BENCHMARK_METRICS="measurement.json", CABINET_BENCHMARK_INPUT="buttons")
        subprocess.run(["./host"], cwd=self.root, env=env, check=True, timeout=5)
        with (self.root / "frames.csv").open() as stream:
            frames = list(csv.DictReader(stream))
        self.assertEqual(len(frames), 3)
        self.assertTrue(all(int(f["input_ns"]) <= int(f["video_ns"]) for f in frames))
        for f in frames:
            self.assertLessEqual(int(f["input_ns"]), int(f["audio_first_ns"]))
            self.assertLessEqual(int(f["audio_first_ns"]), int(f["video_ns"]))
            self.assertLessEqual(int(f["video_ns"]), int(f["audio_last_ns"]))
            self.assertLessEqual(int(f["audio_last_ns"]), int(f["end_ns"]))
        row = bench.read_measurement(self.root / "measurement.json", SimpleNamespace(frames=3, warmup_frames=1), "software")
        result = realtime.analyze(self.root, dict(row, frontend_video_api="opengl"))
        self.assertEqual(result["input_to_video_samples"], 3)
        self.assertEqual(result["audio_single_calls"], 3)
        self.assertEqual(result["audio_batch_calls"], 3)
        self.assertEqual(result["audio_frames"], 15)
        self.assertEqual(result["audio_batch_accepted"], 9)


if __name__ == "__main__":
    unittest.main()
