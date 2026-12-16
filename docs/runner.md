# Standalone runner

`cabinet-runner` runs independently of Home, SQLite, and the library database. It embeds SDL and font/icon assets, and requires FreeType, the Vulkan loader, and the selected core's runtime libraries. See [building](building.md) for a runner-only build.

On x86-64 and ARM64 Linux, the runner installs a seccomp filter before starting SDL or loading the core. It permits UNIX and netlink sockets for local services and device discovery, blocks creation of other socket families, and disables io_uring. Startup fails if the filter cannot be installed. Inherited sockets remain available.

If a core requires network sockets to initialize, launch it with `cabinet-runner --allow-network --core PATH [--rom PATH]` to skip the filter for that run.

The runner's filesystem sandbox requires Landlock ABI 3 or newer on Linux. It allows reads under normal OS permissions and confines file writes, truncation, creation, removal, and renames to `~/.local/share/cabinet/`, `~/.config/cabinet/`, and `/dev/`. A custom `--data-dir` replaces the two Cabinet roots with that profile, which includes its config directory. Writes under `/dev/`, including to device nodes and shared memory in `/dev/shm/`, still require normal OS permissions. ZIP core probes always apply the network filter and default to a Landlock sandbox with no writable directories.

Use `--allow-filesystem` to skip Landlock sandboxing. External save, state, and screenshot destinations may require this override. Startup fails if an enabled sandbox cannot be installed. Previously opened writable files and metadata operations such as chmod are outside this Landlock policy.

Set `CABINET_ALLOW_FILESYSTEM=1` or `CABINET_ALLOW_NETWORK=1` in Home's environment to pass the corresponding flag to runner launches. The core probe also reads `CABINET_ALLOW_FILESYSTEM=1` from its environment and skips Landlock when set.

## Launch content

```sh
./build/cabinet-runner \
  --rom "/games/My Game.gbc" \
  --core ./build/cores/x86_64/gambatte_libretro.so \
  --data-dir /profiles/player-one \
  --windowed --window-size 800x600 --scale nearest --volume 80
```

Supply `--core PATH` and `--rom PATH`. For cores that support contentless sessions, omit `--rom` in a standalone launch or use **Add custom entry** in [Home](library.md#import-and-organize). Standalone contentless sessions default to the core name for the title and `Generic/core-<core filename stem>/` for saves and states.

`--system ID` selects an input/settings profile. When it is omitted, the runner uses the same supported extensions as Home and resolves shared formats using the selected core and format defaults. Use `--system wii` for Wii content with shared disc extensions such as ISO or RVZ. `--help` lists supported IDs and all options.

## Session options

The runner starts fullscreen unless the system has a saved windowed preference. `--windowed` overrides it, and `--window-size WxH` sets the windowed size. Fullscreen changes are saved per system on exit.

| Option | Purpose |
| --- | --- |
| `--title TEXT` | Override the window title. |
| `--system-dir DIR` | Select firmware and system assets. |
| `--save-dir DIR`, `--state-dir DIR` | Override save/state roots, retaining identity subfolders. |
| `--state-file FILE` | Use an exact save/load slot; mutually exclusive with `--state-dir`. |
| `--load-state FILE` | Load a state on startup without changing the save destination. |
| `--paused` | Start in the menu after the first video frame or startup state load. |
| `--skip-exit-confirmation` | Handle SIGINT (Ctrl+C) like SIGTERM and shut down without a confirmation prompt. |
| `--multi-disc` | Show **Select Disc** in the in-game menu when the core provides disk control and reports multiple discs. |
| `--core-option KEY=VALUE` | Set a core option before initialization; repeat for multiple options. |
| `--no-audio`, `--volume 0..100` | Disable audio or set volume. |
| `--audio-latency 1..512` | Set the initial audio queue target in milliseconds; adjustable under Audio during play. |
| `--menu-shortcut start-select\|l3-r3\|home` | Choose the gamepad menu shortcut. Escape always works. |
| `--swap-confirm-cancel` | Swap menu confirm/back buttons. |
| `--core-log-level LEVEL` | Core messages: `debug`, `info`, `warn` (default), `error`, or `off`. |
| `--fast-forward` | Run uncapped with muted audio. Disables VSync, pacing waits, and pause on focus loss for this launch. |
| `--force-runahead` | Override the core list and incomplete-state check for Run-ahead and Preemptive Frames. |
| `--runahead-stats` | Print frontend run-ahead timings to standard output every five seconds and on exit. |
| `--runahead-type single\|preemptive` | Choose the frontend run-ahead mode. Defaults to the saved mode or `single`. |
| `--runahead-frames 1..3` | Set the frame count. Defaults to the saved count or Off. |

Explicit command-line settings override saved preferences for that launch. Settings you change while playing are saved to the active configuration. See [controls](controls.md), [storage](storage.md), and [video](video.md) for configuration scope, save identity, and rendering options. Debug core logs can substantially slow emulation.

For example, add `--runahead-type preemptive --runahead-frames 2` to use two preemptive frames. Add `--force-runahead` to try an unlisted core. Single-instance run-ahead can use software, OpenGL, or Vulkan rendering. Preemptive Frames uses software rendering and frame-based audio. Both modes require working save and restore callbacks.

With `--runahead-stats`, each `[runahead]` summary shows the last and largest snapshot sizes in bytes, plus call counts and average and maximum elapsed milliseconds for `retro_serialize_size()`, `retro_serialize()`, `retro_unserialize()`, and `retro_run()` on retained and speculative frames. Speculative times are per core call. This flag works independently of `--timing-stats` and reports only frontend run-ahead activity. Enable Run-ahead in **Configuration → Advanced** to collect samples.

On supported software cores, continue cycling the Run-ahead setting in **Configuration → Advanced** to reach Preemptive Frames. It keeps up to three recent states and replays those frames with the latest input after a change, muting replay audio and video. With steady input it saves one state and runs one frame per step. The two modes are mutually exclusive. With `--runahead-stats`, `[preemptive]` reports show replay calls instead of speculative calls.

For a multi-disc game, pass the core's playlist as content with `--rom "/games/My Game.m3u" --multi-disc`. When the game requests another disc, open the in-game menu, choose **Select Disc**, and select the requested disc. The runner resumes the same session and closes the virtual tray after the game has had time to see it open.

## Audio latency

Use `--audio-latency 30` to try a smaller playback queue with either frame-based or callback audio. You can change Audio latency under Configuration → Audio during play, in 1 ms steps from 1 to 512 ms, or select Auto for the default target. Changes are saved per system in `config/audio/<system>.conf`, or for the game when a game config is active. The requested target has a floor of two SDL playback periods when the device reports its period. Frame-based audio also needs at least one core frame's worth of samples. A core can raise the target with `RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY`.

With Auto selected, callback audio targets 60 ms and frame-based audio targets 60 ms or three core frame periods, whichever is greater. Use `--timing-stats` to see the effective `audio_target_ms`, measured stream queue depth, and empty queue samples. The queue target measures buffered audio in the frontend.

## Audio callbacks

The runner services libretro's optional `RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK` on the runner thread, including between video frames. SDL converts the sample rate.

The producer is inactive while paused, fast-forwarding, or running without an audio device, and is stopped before save/load operations and core shutdown. Frontend run-ahead is unavailable for cores using callback audio.

## Dual-screen DS and 3DS

For melonDS DS (`--system nds`) and Azahar (`--system 3ds`), `--dual-screen` places the top screen in the main window and the bottom screen in a second resizable window. The bottom window opens on another display when available. Both views share one emulation clock; only the main window controls pacing and displays menus/stats.

Either window can retain gameplay focus. Closing either opens quit confirmation. Scaling and aspect settings apply to both views, and touch follows the bottom view with captured drags clamped to its edges. The mode temporarily fixes the core to a top/bottom layout with swapping disabled; saved layout preferences remain available without the flag.

Enable dual-screen in Home's **Settings** or set `CABINET_DUAL_SCREEN=1` to pass the flag to runner launches. Builds with `-DCABINET_ARMADA_DRM=ON` can lease the bottom panel directly in Armada Game Mode. See [Armada dual-screen output](armada-dual-screen.md).
