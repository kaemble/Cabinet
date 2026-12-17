# Cabinet

Cabinet is a game library and libretro frontend for Linux x86 and ARM64. Its goal is to make importing and playing games straightforward, with sensible defaults and optional per-system and per-game configuration.

## Supported systems

- Game Boy / Game Boy Color (Gambatte)
- Game Boy Advance (mGBA)
- GameCube (Dolphin)
- Wii (Dolphin)
- Game Gear (PicoDrive)
- Microsoft Xbox (hakuX-lr) 
- Nintendo Entertainment System / Famicom (FCEUmm)
- Nintendo 3DS (Azahar)
- Nintendo 64 (Mupen64Plus-Next)
- Nintendo DS (MelonDS)
- Sega Genesis / Mega Drive (PicoDrive)
- Sega Master System (PicoDrive)
- Sega Saturn (Mednafen-Saturn)
- Sony PSP (PPSSPP)
- Sony PlayStation (SwanStation)
- Sony PlayStation 2 (PCEE2 on x86, ARMSX2 on ARM64)
- Super Nintendo (Bsnes)
- TurboGrafx-16 / PC Engine (Mednafen-PCE)

## Documentation

- [Building and packaging](docs/building.md): dependencies, runner-only builds, installation, Debian containers, and AppImages.
- [Home library](docs/library.md): importing games, ZIP archives, firmware, and library management.
- [Standalone runner](docs/runner.md): launching content, command-line options, and dual-screen output.
- [Controls and configuration](docs/controls.md): keyboard/gamepad mappings, menus, hotkeys, and per-game settings.
- [Saves and storage](docs/storage.md): data locations, game identity, backups, and state compatibility.
- [Video and performance](docs/video.md): scaling, hardware rendering, and frame pacing.
- [Core builds](docs/cores.md): pinned sources, architectures, bundle verification, and core-specific requirements.
- [Testing](docs/testing.md): automated tests, screenshots, and hardware checks.
- [Armada dual-screen output](docs/armada-dual-screen.md): direct panel rendering and device validation.
- [Coding style](docs/style.md) and [design](docs/design.md).

Compatibility depends on the core, content, and graphics driver.

Cabinet doesn't download games, BIOS, firmware or key files. Bring dumps of games and consoles you own.
