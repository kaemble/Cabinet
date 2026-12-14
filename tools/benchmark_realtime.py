#!/usr/bin/env python3
"""Compare paced Cabinet and RetroArch sessions with audio and VSync enabled.

Example: python3 tools/benchmark_realtime.py --system psx --core-api vulkan --resolution-scale 1 --repeats 1

Play live or select a single game and supply a raw core state and/or RetroPad script.
Frames count retro_run calls. The per-trial CSV and raw traces separate core cadence,
new image delivery, audio callbacks, Vulkan presentation and software input latency proxies.
No physical input or scanout timestamps are available. See docs/video.md.
"""
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import sys

import benchmark_frontends as bench

LAYER = "VK_LAYER_Cabinet_timing"
BUTTONS = "B Y SELECT START UP DOWN LEFT RIGHT A X L R L2 R2 L3 R3".split()
SERIES = ("frame", "run", "video", "present", "queue", "input_to_video", "input_to_present",
          "event_to_input", "event_to_video", "event_to_present",
          "audio", "audio_longest_callback", "audio_input_to_video", "input_to_video_excluding_audio")
STATS = ("mean", "p50", "p95", "p99", "p999", "max", "std")
AUDIO_COUNTS = ("audio_single_calls", "audio_batch_calls", "audio_frames", "audio_batch_accepted")
FIELDS = ["target_hz", "rate_changes", "speed_pct", "images", "duplicates", "no_video_calls",
          "input_calls", "changes", "coalesced", "present_errors", "frame_mae_ms", "short_frames", "long_frames",
          "long_pct", "long_presents", "present_mae_ms", "trace_dir", "audio_active_runs", *AUDIO_COUNTS]
for series in SERIES:
    FIELDS += [series + "_samples"] + [f"{series}_{stat}_ms" for stat in STATS]


def add_options(parser):
    parser.add_argument("--audio-latency", type=int, default=64, choices=range(1, 513), metavar="MS",
                        help="Requested audio buffer in both frontends (default: 64 ms)")
    parser.add_argument("--state", type=Path, help="Raw libretro serialization loaded before warmup (single game)")
    parser.add_argument("--input-script", type=Path, help="RetroPad CSV frame,buttons or time_ms,buttons (single game)")


def input_sequence(path, calls):
    changes = []
    last = -1
    with path.open(newline="") as stream:
        rows = csv.DictReader(stream)
        if rows.fieldnames not in (["frame", "buttons"], ["time_ms", "buttons"]):
            raise ValueError("Expected input script header frame,buttons or time_ms,buttons")
        mode = rows.fieldnames[0]
        for row in rows:
            when = int(row[mode])
            if mode == "time_ms":
                when *= 1_000_000
            if (when < 0 or (mode == "frame" and when >= calls) or when >= 2**62 or
                    when <= last or None in row or row["buttons"] is None):
                raise ValueError(f"Invalid or unordered input change on line {rows.line_num}")
            last = when
            buttons = row["buttons"].strip().upper()
            mask = 0
            for name in buttons.split("+") if buttons else []:
                if name.strip() not in BUTTONS:
                    raise ValueError(f"Unknown RetroPad button on line {rows.line_num}: {name}")
                mask |= 1 << BUTTONS.index(name.strip())
            if mask != (changes[-1][1] if changes else 0):
                changes.append((when, mask))
    if not changes:
        raise ValueError("Input script has no button changes")
    return mode, changes


def prepare(args, games, artifacts, wrapper):
    if len(games) != 1 and (args.state or args.input_script):
        raise ValueError("Select one ROM for --state or --input-script")
    scene = {"input": "live", "state": "boot"}
    if args.state:
        args.state = args.state.resolve(strict=True)
        scene["state"] = str(args.state)
        scene["state_sha256"] = hashlib.sha256(args.state.read_bytes()).hexdigest()
    if args.input_script:
        args.masks = artifacts / "buttons.txt"
        mode, changes = input_sequence(args.input_script, args.frames + args.warmup_frames)
        with args.masks.open("w") as output:
            print(mode, file=output)
            for when, mask in changes:
                print(when, mask, file=output)
        scene.update(input="scripted P1 RetroPad", mode=mode, changes=len(changes))
        scene["input_sha256"] = hashlib.sha256(args.masks.read_bytes()).hexdigest()
    args.layers = wrapper.parent
    (args.layers / "timing.json").write_text(json.dumps({
        "file_format_version": "1.0.0", "layer": {
            "name": LAYER, "type": "GLOBAL", "library_path": str(wrapper),
            "api_version": "1.3.0", "implementation_version": "1", "description": "Cabinet queue timing"}
    }) + "\n")
    return {"measurement": "Monotonic core, callback and Vulkan present timestamps, in nanoseconds",
            "scene": scene, "audio": True, "audio_latency_ms": args.audio_latency, "vsync": True}


def configure_trial(args, env, presenter):
    for key in ("CABINET_BENCHMARK_INPUT", "CABINET_BENCHMARK_STATE"):
        env.pop(key, None)
    if args.input_script:
        env["CABINET_BENCHMARK_INPUT"] = str(args.masks)
    if args.state:
        env["CABINET_BENCHMARK_STATE"] = str(args.state)
    if presenter.startswith("vulkan"):
        key = "VK_LAYER_PATH" if env.get("VK_LAYER_PATH") else "VK_ADD_LAYER_PATH"
        for name, value in ((key, str(args.layers)), ("VK_INSTANCE_LAYERS", LAYER)):
            env[name] = os.pathsep.join(filter(None, (value, env.get(name))))


def distribution(values):
    ordered = sorted(values)
    if not ordered:
        return {}

    def percentile(fraction):
        index = fraction * (len(ordered) - 1)
        lower = int(index)
        return ordered[lower] + (index - lower) * (ordered[math.ceil(index)] - ordered[lower])

    return dict(zip(STATS, [statistics.fmean(ordered), percentile(.5), percentile(.95),
                            percentile(.99), percentile(.999), ordered[-1], statistics.pstdev(ordered)]))


def analyze(profile, row):
    with (profile / "frames.csv").open() as stream:
        frames = list(csv.DictReader(stream))
    with (profile / "presents.csv").open() as stream:
        presents = [{k: int(v) for k, v in p.items()} for p in csv.DictReader(stream)]
    if len(frames) != row["core_calls"] or not frames:
        raise ValueError("Incorrect frame trace length")
    result = dict(trace_dir=profile, images=0, duplicates=0, no_video_calls=0, input_calls=0,
                  changes=0, coalesced=0, rate_changes=0, short_frames=0, long_frames=0, present_errors=0,
                  audio_active_runs=0)
    result.update(dict.fromkeys(AUDIO_COUNTS, 0))
    samples = {name: [] for name in SERIES}
    periods = []
    hz = last_image = previous_stop = None
    previous_present = None
    index = 0
    for fields in frames:
        rate = float(fields.pop("target_hz"))
        if not math.isfinite(rate) or rate <= 0:
            raise ValueError("Missing core frame rate")
        if hz is not None and rate != hz:
            result["rate_changes"] += 1
        hz = rate
        f = {k: int(v) for k, v in fields.items()}
        start, end, stop = f["start_ns"], f["end_ns"], f["next_ns"]
        query, video = f["input_ns"], f["video_ns"]
        if (previous_stop not in (None, start) or not start <= end <= stop or stop <= start or
                any(t and not start <= t <= end for t in (query, video))):
            raise ValueError("Invalid timestamp order")
        previous_stop = stop
        period = 1000 / hz
        periods.append(period)
        interval = (stop - start) / 1e6
        samples["frame"].append(interval)
        samples["run"].append((end - start) / 1e6)
        for name in AUDIO_COUNTS:
            result[name] += f[name]
        result["audio_active_runs"] += bool(f["audio_single_calls"] or f["audio_batch_calls"])
        samples["audio"].append(f["audio_total_ns"] / 1e6)
        samples["audio_longest_callback"].append(f["audio_max_ns"] / 1e6)
        result["short_frames"] += interval < .5 * period
        result["long_frames"] += interval > 1.5 * period
        result["images"] += f["images"]
        result["duplicates"] += f["duplicates"]
        result["no_video_calls"] += not (f["images"] or f["duplicates"])
        result["input_calls"] += bool(query)
        result["changes"] += f["changes"]
        result["coalesced"] += max(0, f["changes"] - 1)
        event = f["event_ns"]
        if event:
            samples["event_to_input"].append((query - event) / 1e6)
        if video:
            if last_image:
                samples["video"].append((video - last_image) / 1e6)
            last_image = video
        paired = f["images"] == 1 and 0 < query <= video
        if paired:
            audio_time = f["audio_input_to_video_ns"]
            if not 0 <= audio_time <= min(video - query, f["audio_total_ns"]):
                raise ValueError("Invalid audio duration between input and video")
            samples["input_to_video"].append((video - query) / 1e6)
            samples["audio_input_to_video"].append(audio_time / 1e6)
            samples["input_to_video_excluding_audio"].append((video - query - audio_time) / 1e6)
            if event:
                samples["event_to_video"].append((video - event) / 1e6)
        while index < len(presents) and presents[index]["start_ns"] < stop:
            p = presents[index]
            index += 1
            at = p["start_ns"]
            if not start <= at <= p["end_ns"] <= stop or (previous_present and at < previous_present):
                raise ValueError("Invalid present trace")
            if p["result"] not in (0, 1000001003):  # VK_SUCCESS or VK_SUBOPTIMAL_KHR
                result["present_errors"] += 1
                continue
            if previous_present:
                samples["present"].append((at - previous_present) / 1e6)
            previous_present = at
            samples["queue"].append((p["end_ns"] - at) / 1e6)
            if paired and at >= video:
                samples["input_to_present"].append((at - query) / 1e6)
                if event:
                    samples["event_to_present"].append((at - event) / 1e6)
                paired = False
    if row["frontend_video_api"].startswith("vulkan") and result["present_errors"]:
        raise ValueError("Vulkan queue present failed")
    if index != len(presents) or not result["images"]:
        raise ValueError("Incomplete video or presentation trace")
    if row["frontend_video_api"].startswith("vulkan") and not samples["present"]:
        raise ValueError("Missing Vulkan queue trace. Check layer discovery and use a longer run.")
    if not math.isclose(sum(samples["frame"]) / 1000, row["measured_s"], abs_tol=1e-6):
        raise ValueError("Frame trace duration differs from measured time")
    result["long_pct"] = 100 * result["long_frames"] / len(frames)
    result["speed_pct"] = 100 * sum(periods) / sum(samples["frame"])
    result["frame_mae_ms"] = statistics.fmean(abs(t - p) for t, p in zip(samples["frame"], periods))
    if not result["rate_changes"]:
        result["target_hz"] = hz
        if samples["present"]:
            result["present_mae_ms"] = statistics.fmean(abs(t - period) for t in samples["present"])
            result["long_presents"] = sum(t > period * 1.5 for t in samples["present"])
    for name, values in samples.items():
        result[name + "_samples"] = len(values)
        for stat, value in distribution(values).items():
            result[f"{name}_{stat}_ms"] = round(value, 6)
    return result


def describe(row):
    def ms(key):
        return f"{row[key]:.2f}" if key in row else "n/a"

    events = ""
    if row["changes"]:
        events = (f" | scheduled→video p95 {ms('event_to_video_p95_ms')} ms"
                  f" | scheduled→present p95 {ms('event_to_present_p95_ms')} ms")
    return (f"speed {row['speed_pct']:.2f}% | frame p50/p99 {ms('frame_p50_ms')}/{ms('frame_p99_ms')} ms"
            f" | long {row['long_pct']:.2f}% | present p99 {ms('present_p99_ms')} ms"
            f" | audio per run p95 {ms('audio_p95_ms')} ms"
            f" | audio between input and video p95 {ms('audio_input_to_video_p95_ms')} ms"
            f" | input→video p95 {ms('input_to_video_p95_ms')} ms"
            f" | input→present p95 {ms('input_to_present_p95_ms')} ms{events}")


def summarize_results(cases, results):
    groups = {}
    for row in results:
        if row["status"] == "ok":
            key = (row["rom"], row["api"], row["frontend_video_api"], row["resolution_scale"], row["frontend"])
            groups.setdefault(key, []).append(row)
    print("Median trial statistics")
    for (game, api, presenter, scale, frontend), group in groups.items():
        stats = {key: statistics.median(r[key] for r in group) for key in FIELDS
                 if key != "trace_dir" and all(key in r for r in group)}
        print(f"{game} {api}/{presenter} {scale}x {frontend} ({len(group)} trials): {describe(stats)}")


if __name__ == "__main__":
    try:
        sys.exit(bench.main(sys.modules[__name__]))
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        sys.exit(str(error))
