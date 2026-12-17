# Cabinet design

Cabinet is a controller-friendly game library and libretro frontend for Linux x86-64 and aarch64. Its goal is to make importing and playing games straightforward, with sensible defaults and optional per-system and per-game configuration.

## Architecture

| Component | Responsibility |
| --- | --- |
| **Home** (`cabinet`) | Import and browse games, select cores, manage library metadata, and start and monitor game sessions. |
| **Runner** (`cabinet-runner`) | Load the core and content, provide libretro callbacks, route input, play audio, present video, and manage the in-game menu and saves. |
| **Libretro core** | Run the emulated system and provide the features it supports, such as save states and disc switching. |

Home and the runner use SDL for windows, rendering, and input. Each game runs in a separate runner process. The runner makes frontend calls into the core and renders through SDL on its main thread. Home stays available to report launch failures and return the user to the library.

The runner loads the core library, registers callbacks, initializes the core, and loads content. It then runs the emulation loop using the core's audio and video timing. On exit it flushes save data, unloads the content, deinitializes the core, and closes the library.

## Interaction and defaults

- Keep the library and in-game menus navigable with a controller or keyboard. Use visible focus indicators and show the active confirm and back buttons.
- Route navigation to the overlay while the game is paused. Use mapped gameplay input while playing.
- Default to the core's aspect ratio, sharp bilinear scaling, and a shader stack with all effects off.
- Choose the bundled core for the selected system by default and allow custom cores. Keep artwork optional and expose core-dependent actions according to the active core's capabilities.
- Preserve source files on import and removal. Give each library entry a stable identity so relocation preserves its saves and configuration.
- Keep the interface responsive during import and launch, and show actionable errors for missing content, missing cores, and failed launches.

The key design principle is: **make the common path simple, and keep advanced configuration available without making it mandatory.**

See [Home library](library.md), [controls and configuration](controls.md), [video and performance](video.md), and [saves and storage](storage.md) for behavior and defaults. The [core lockfile](../cores.lock.json) defines the bundled catalog and architecture-specific selections.
