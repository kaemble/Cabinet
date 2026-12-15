# Saves and storage

## Locations

| Data | Default location |
| --- | --- |
| Library database | `~/.local/share/cabinet/library.sqlite3` |
| Box art | `~/.local/share/cabinet/boxart/<game identity>.png` |
| Firmware and system assets | `~/.local/share/cabinet/system/` |
| Battery and core-managed saves | `~/.local/share/cabinet/saves/` |
| Save states | `~/.local/share/cabinet/states/` |
| Global runner preferences | `~/.config/cabinet/runner.conf` |
| System settings and bindings | `~/.config/cabinet/{video,input}/` |
| Per-game configuration | `~/.config/cabinet/games/<system>/<game identity>/` |

`--data-dir DIR` places game data under `DIR` and all configuration under `DIR/config/`. Home passes this root to its runner. Explicit `--system-dir`, `--save-dir`, and `--state-dir` override individual locations; the ROM directory is never implicitly used for saves, and ROMs are not modified.

## Identity and layout

Library games have permanent IDs and save folders named after their ROMs. Title edits and ROM relocation preserve both. Removing a game reserves its folder so another entry cannot claim its saves.

```text
~/.local/share/cabinet/
  saves/<system>/<save name>/
    <game name>.srm
    <game name>.rtc
    cabinet-game.txt
  states/<system>/<save name>/
    cabinet-game.txt
    <core>/<core fingerprint>.state
    <core>/<core fingerprint>.state.txt
```

Core-managed files retain their native structure, such as Flycast VMU files. Flycast and SwanStation basename-based cards are copied to expected names after relocation without overwriting destinations; other custom core layouts may need manual renaming.

Home passes `--game-id ID --save-name NAME` to the runner. Standalone launches can supply the same values. Without `--save-name`, the ID names the folder. Without `--game-id`, identity falls back to a content hash or canonical-path hash under `Generic`, even with `--system`; moving path-identified content changes that identity.

Plain-text manifests record game identity, title, content basename, system, and core version. State manifests and sidecars include the core's FNV-1a compatibility fingerprint, and sidecars also record timestamps.

## Persistence and recovery

Battery RAM and RTC load at startup and save on change every ten seconds and on exit. The runner copies live battery memory on the core thread and writes periodic snapshots in the background. Writes use temporary files followed by rename. The runner moves empty or oversized `.srm` files aside in the same save folder with a `.rejected` suffix and starts with the core's initial save RAM. If the name is taken, it adds a number. Incompatible `.rtc` sizes cause a launch error. Loading a state also changes the battery memory saved afterward.

Cabinet retains one previous complete version with a `.bak` suffix, including state metadata. Load a backup state with `--load-state FILE`; to restore battery/RTC data, close the runner and copy the backup over the live file. Files written directly by cores are managed by those cores.

There is one default state slot per game and core binary, with payloads up to 512 MiB. The runner fingerprints the core when it first needs to resolve or use a state slot, and a default save creates the state manifest. Changing the core binary selects a separate slot. An explicit state load rejects a conflicting fingerprint when metadata is present. Preserve the matching ROM and core binary for important states; matching version labels do not guarantee compatibility across builds or architectures. Battery-save compatibility between cores also varies.

The runner restores total active playtime from `cabinet-game.txt`, starting at zero if no valid value exists. It checkpoints the total in the background every 15 seconds and on exit when changed. Home reads the file at startup and after a game exits, caching its playtime in the library for display. Playtime excludes paused time. A crash can lose time since the last completed checkpoint.
