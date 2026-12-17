# Video and performance

## Scaling and resolution

**Configuration → Video** or `--scale MODE` selects scaling:

| Mode | Behavior |
| --- | --- |
| `sharp-bilinear` (default) | Nearest-neighbor integer enlargement, then bilinear sampling to the final size; uses bilinear directly below 2x enlargement. |
| `nearest` | Nearest-neighbor sampling. |
| `bilinear` | Linear filtering. |
| `integer` | Largest whole-number enlargement that fits, centered with borders; shrinks proportionally if the source is too large. |

`--aspect-ratio auto|16:9|4:3|8:7|stretch` overrides the saved aspect setting. Auto uses the core's ratio, fixed ratios fit inside the window, and Stretch fills it. `--stretch` and `--keep-aspect` select Stretch and Auto. Integer scaling preserves source pixel shape and takes precedence over aspect ratio; high-DPI scaling uses drawable pixels.

Internal resolution is available when advertised by the core and increases GPU load and memory use. Dolphin, Mupen64Plus-Next, Flycast, and melonDS DS require a confirmed restart to apply it. melonDS DS uses OpenGL Compute at every internal resolution. Resolution and other video settings follow [system/game configuration scope](controls.md#settings-scope).

## Shaders

Open **Configuration → Video → Shaders** on an OpenGL, GLES2, or Vulkan renderer. Effects default off and run from top to bottom. Left/right toggles the selected effect, and confirm opens the parameters of an enabled effect. Left/right adjusts a parameter, and confirm opens its value list.

Press North or S to group enabled effects at the top while preserving their order. Press West or M to move an effect with up/down. Confirm or press the move button again to accept, or cancel to restore the order. The bottom-bar actions also support the mouse.

Effects follow system/game settings scope. Each dual-screen viewport filters its own visible crop. Effects normally run at source resolution before scaling, with menus and text drawn afterward. Shader pages keep gameplay undimmed.

| Effect | Controls and behavior |
| --- | --- |
| Color correction | Brightness, contrast, saturation, gamma, and RGB gain. Neutral values are 0% brightness and 100% for the other controls. |
| CAS | AMD Contrast Adaptive Sharpening in linear light. Adaptation defaults to 0% and intensity to 100%. Set intensity to 0% to bypass sharpening. |
| SMAA | Three-pass antialiasing with color or luminance edges, edge threshold, search distances, corner rounding, and debug views. Place it before CRT-Geom to antialias at source resolution. Lookup textures are embedded. |
| CRT-Geom | Curvature, gamma, tilt, overscan, mask, scanline, and interlacing controls. Runs at output resolution, which also becomes the input resolution for subsequent effects. Interlacing applies to inputs of at least 400 lines per viewport. Zero overscan blanks the image, and negative overscan mirrors the axis. |
| Film grain | Gaussian grain with intensity, variance, mean, and signal-to-noise ratio controls. Defaults are 50%, 40%, 50%, and 6. Higher signal-to-noise ratios reduce grain in brighter pixels; zero disables this attenuation. Set intensity to zero to preserve the input. |
| Chromatic aberration | Independent RGB offsets on both axes, from −1% to +1% of the viewport in 0.01% steps. |
| Vignette | Centered falloff with strength from 0% (unchanged) to 100% (full darkening). |
| Auto HDR | Expands bright pixels using a luminance shoulder. Set Display peak to the screen’s peak brightness in nits (default 400). Shoulder start and power control which highlights expand and how quickly. |
| Perceptual HDR | Expands highlights in ICtCp perceptual color space. Amplification defaults to 2.5×. |

Launch cabinet-runner with `--hdr`, then enable an HDR effect under **Configuration → Video → Shaders**. The runner requests a floating-point linear scRGB surface for each Vulkan window and a 10-bit HDR10 surface for the native Armada Vulkan lease. Each output falls back to SDR if its surface lacks the required format. OpenGL cores and the Armada GBM and CPU paths use SDR. HDR effects run after SDR effects and only on HDR outputs. If both HDR effects are enabled, they run in their relative stack order.

Shader attribution and license notices are recorded in the [effect sources](../assets/shaders/effects/) and [third-party notices](../third_party/).

### Adding effects

Put configurable GLSL in `assets/shaders/effects/` and match the effect ID to the filename. Internal shaders live in `assets/shaders/internal/`. The JSON metadata between `// cabinet-shader-begin` and `// cabinet-shader-end` defines the ID, display name, entry function, and ordered parameters. Prefix metadata lines with `// `. Each parameter specifies a symbol, label, description, aligned integer bounds, step and `initial`, and a scale for the shader float. Use `suffix`, `display_scale`, and `decimals` to format menu values.

The entry function takes RGB and one float per parameter in metadata order and returns RGB. Effects support up to 20 parameters, packed into GL/GLES uniforms and Vulkan push constants. With `"context": true`, the function receives viewport coordinates and a frame counter after RGB. Contextual effects can query `frame_size()`, `output_size()`, and `frame_texel_size()`, or sample the viewport with `sample_frame(position)`. Use `"resolution": "output"` to render at viewport output resolution. Saved values follow metadata order and must match the parameter count.

For multipass effects, enable context and list up to four functions in `"passes"`, ending with the main `"entry"`. These functions return RGBA. Use `CABINET_PASS` for the zero-based pass index and `sample_pass_0(position)` and related helpers for earlier pass results. An effect can declare up to three lookup textures using `name`, `width`, `height`, `channels`, `linear`, and `data` (base64-encoded zlib bytes). See [SMAA](../assets/shaders/effects/smaa.glsl) for a complete multipass example.

Run `cmake --build build --parallel "$(nproc)"` to regenerate the effect catalog, menu metadata, GL/GLES sources, and Vulkan SPIR-V under `build/generated/shaders/`. Effect passes share one fullscreen vertex shader per backend. Armada display shaders are generated when `CABINET_ARMADA_DRM` is enabled. Installed applications embed the shaders.

## Hardware rendering

Software, OpenGL/OpenGL ES, and Vulkan cores are supported. `--opengl` and `--vulkan` select the preferred hardware API; if both appear, the last wins. Dolphin, Flycast, SwanStation, Mupen64Plus-Next, PCEE2, and ARMSX2 prefer Vulkan by default. hakuX-lr requires Vulkan. PPSSPP and Azahar prefer OpenGL. A core must implement the selected backend and may also require a renderer option.

ArmadaOS builds prefer SDL's `vulkan` renderer for software cores, which supports Cabinet's shader effects. If unavailable, Cabinet falls back to SDL's normal renderer selection. `SDL_RENDER_DRIVER` overrides the preference. See [Armada dual-screen output](armada-dual-screen.md) for leased panel rendering.

For Mupen64Plus-Next, **Advanced** selects RDP/RSP plugins, GLideN64 threading, and texture filtering. ParaLLEl-RDP (Vulkan) is the default and selects an LLE RSP. With `--opengl`, the default is GLideN64 with N64 3-point filtering. Saved and explicit plugin choices take precedence over these defaults. Each renderer has separate internal-resolution settings. Renderer changes require a restart.

Dolphin requires the system root containing `dolphin-emu/Sys`:

```sh
./build/cabinet-runner --rom /games/game.rvz \
  --core ./build/cores/x86_64/dolphin_libretro.so --vulkan \
  --system-dir ./build/cores/x86_64/system
```

GL/GLES shares textures with the core and keeps its context across menus and window changes. Vulkan shares the device with SDL and copies core frames into runner-owned images for SDR output and paused display. Screenshots can require GPU readback. See [testing](testing.md) for graphics validation.

## Frame pacing

**Advanced → VSync / VRR** applies immediately and follows system/game scope. With frame-based audio, fixed refresh rates within 0.5% of the core rate or a multiple use a small audio resampling adjustment. Other refresh rates use content-rate scheduling. Unknown refresh rates or unavailable VSync use timer pacing.

Pause and resume reset timing and prime audio. While fast-forward is active, pacing, VSync, and audio are disabled.

[Callback audio](runner.md#audio-callbacks) follows playback demand independently of video scheduling. It keeps native timing without queue-feedback speed correction and uses swap interval 1 to allow audio service between low-rate video frames.

`--no-vsync` requests timer pacing. `--vrr` uses content-rate presentation with VSync and assumes VRR is already enabled in the display/driver/compositor; it does not enable or verify hardware VRR.

With VSync off, the runner skips presenting unchanged gameplay frames during timer-paced play and fast-forward. Window redraws, overlay changes, and screenshots still trigger a draw. Active shader effects keep drawing so frame-dependent effects keep advancing.

## Diagnostics and benchmarks

`--timing-stats` prints five-second and final summaries covering core/present CPU time, presentation interval variation, late deadlines, repeated frames, and audio queue feedback. The configuration line shows the accepted swap interval, target rate, and core-clock pacing. `idle_presents` counts presents without a core call, `catchup_presents` counts those with multiple calls, and `skipped_presents` counts unchanged frames skipped while timer-paced. Empty software queues do not establish hardware audio underruns, and SDL submission timing does not measure physical scanout.

For throughput comparisons, use the same ROM, scene, internal resolution, and window size:

```sh
./build/cabinet-runner --rom /games/game.rvz \
  --core ./build/cores/x86_64/dolphin_libretro.so \
  --fast-forward --timing-stats --windowed --window-size 1280x720 --opengl
```

Repeat with `--vulkan`. Reports include `elapsed_s`, `runs_per_s` (core calls), `video_fps` (new frames), and the negotiated `video_api`. Core calls may cover multiple video intervals, so call rate is not necessarily game frame rate. `--load-state FILE` resets timing counters after loading; `--frames` still counts display loops from startup.

`tools/benchmark_frontends.py` automates repeated, uncapped trials with isolated settings, saves, and shader caches. To compare OpenGL and Vulkan presentation for software-rendered cores in Cabinet:

```sh
python3 tools/benchmark_frontends.py --frontend cabinet --core-api software \
  --system gb --system gba --system nes --system snes --repeats 4
```

Use `--presentation-api` for software cores and `--core-api` for hardware cores. Software cores default to OpenGL and Vulkan presentation at 1× internal resolution. Hardware cases default to supported 1× and 4× resolutions. Use `--resolution-scale` for other scales and `--scale` for window scaling. The optional `vulkan-gpu` presenter uses SDL's GPU renderer and lacks Cabinet shader effects.

For a build-to-build comparison, repeat `--frontend /path/to/runner` with each executable and choose an even repeat count to balance run order. Use `--prepare-only` to review commands, settings, and environments before running. The benchmark validates hardware GPU acceleration and records results under `references/benchmarks/` by default. Run [benchmark_frontends.py](../tools/benchmark_frontends.py) with `--help` for the full set of filters and overrides.

Each trial warms up for 600 core calls and measures the next 3600 by default. The summary reports median core calls per second by game, API pair, resolution, and frontend. A CPU-bound core can hide presentation differences.

**Interface → Show stats** displays new video frames per second, average presentation interval, and core idle percentage. Idle measures time outside synchronous `retro_run()` calls, excluding asynchronous worker activity; it is not total CPU utilization. Measurements pause in menus and restart on resume.

### Real-time gameplay comparison

[benchmark_realtime.py](../tools/benchmark_realtime.py) runs paced sessions with fullscreen VSync, audio sync, and a 64 ms audio target (adjustable with `--audio-latency`). It uses the same trial isolation and GPU checks as the throughput benchmark and also needs Vulkan headers with `vk_layer.h`. Keep display, compositor, refresh, and audio settings consistent, and keep each window focused.

These examples replay input for Sonic the Hedgehog (USA/Europe) in PicoDrive and Crash Bandicoot (USA) in SwanStation:

```sh
python3 tools/benchmark_realtime.py --system md --presentation-api vulkan \
  --input-script tools/sonic-md.csv --warmup-frames 900 --frames 900 --repeats 3
python3 tools/benchmark_realtime.py --system psx --core-api vulkan --resolution-scale 1 \
  --input-script tools/crash-psx.csv --warmup-frames 3450 --frames 900 --repeats 3
```

Use `--rom` to select one match when needed. Check that both frontends reach the same scene after warmup. The harness uses a PS1 BIOS from `roms/` when available. You can also play live or start from a compatible raw `retro_serialize` payload using `--state FILE`. Input scripts and startup states each require a single selected ROM.

#### Input replay

A script sets the complete player-one digital RetroPad state until the next change. Use increasing integer positions and button names joined with `+`. Leave the second column empty to release all buttons. Available buttons are `A B X Y START SELECT UP DOWN LEFT RIGHT L R L2 R2 L3 R3`. Other inputs remain live. Keep them neutral. The proxy still calls the frontend input callback before substituting the scripted result.

- `frame,buttons` counts core calls starting at zero, including warmup. Use this for matching game progress, as in the example above.
- `time_ms,buttons` schedules changes in milliseconds from the start of **measurement**. Use this to include the wait for the next RetroPad query in the latency estimate. Warmup uses a neutral pad. Start from a gameplay state for a controlled scene. The game can diverge when two frontends latch a change on different calls.

Example timed script:

```csv
time_ms,buttons
23,RIGHT
357,RIGHT+B
461,RIGHT
980,
```

Space changes apart and vary their phase relative to the frame period. Check `changes` against the scheduled count in metadata. The last change due at the first query in a call wins, and `coalesced` counts any earlier changes that were superseded.

#### Reading the results

The CSV under `references/benchmarks/realtime-*.csv` contains one row per trial. Its sibling `.artifacts` directory holds the settings, hashes, commands, logs and per-trial `frames.csv` and `presents.csv` traces. These use monotonic nanoseconds. The proxy buffers samples in memory and writes them after the final measured interval. Each series has a sample count, mean, population standard deviation, interpolated p50/p95/p99/p99.9 and maximum in milliseconds. Empty statistics indicate unavailable samples.

| Series | What is measured |
| --- | --- |
| `frame` | Time between consecutive core call starts, including frontend work and waits |
| `run` | Elapsed time inside the core call, including synchronous frontend callbacks |
| `video` | Intervals between first non-null video callbacks in calls that produced an image. Null callbacks count as duplicates |
| `present`, `queue` | Intervals between successful Vulkan presentation requests and time spent inside each `vkQueuePresentKHR` call |
| `input_to_video`, `input_to_present` | First player-one input query return to the following new video callback or Vulkan presentation request in the same core interval |
| `event_to_input`, `event_to_video`, `event_to_present` | Timed script deadline to each of those three points. Available only for `time_ms` scripts |
| `audio`, `audio_longest_callback` | Total time in synchronous libretro audio callbacks and the longest such callback per core call, with zeros for calls that submit no audio |
| `audio_input_to_video`, `input_to_video_excluding_audio` | Audio callback time within the paired input-to-video interval and the time remaining in that same interval |

Check `speed_pct` is near 100%, then compare `frame_p99_ms`, `frame_mae_ms` (mean absolute deviation from the nominal frame period), and `long_pct` (intervals above 1.5 nominal periods). Check image and duplicate counts because some cores repeat images or advance multiple periods per call.

To investigate long intervals, compare per-call frame and audio callback timings in `frames.csv`. Use `input_to_video_excluding_audio` for the paired interval with audio time removed. Percentiles from separate columns cannot recover the percentile of a difference.

A trial-local Vulkan layer records presentation requests. OpenGL trials report core, input, and video callback timing. Compare sample counts before comparing latency percentiles. The input metrics measure software timing from a scripted event or input query through a video callback or presentation request. Physical input-to-photon latency requires external instrumentation.
