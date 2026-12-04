#include "archive_fixture.h"
#include "game_process.h"
#include "library.h"
#include "rom_archive.h"
#include "test_support.h"
#include <SDL3/SDL.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

static void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

int main(int argc, char** argv)
{
    try
    {
        require(argc == 4, "Expected runner, memory core, and path core");
        TestDirectory directory("cabinet-zip-core");
        require(SDL_setenv_unsafe("HOME", directory.path.c_str(), 1) == 0, "Could not isolate the ROM cache");
        require(SDL_Init(0), SDL_GetError());
        const auto zip = directory.path / "game.zip";
        write_zip(zip, {{"nested/Game.sfc", "ROM fixture"}});
        Library library(directory.path / "library.sqlite3");
        Game imported{0, zip.string(), "Game", "snes", argv[2]};
        imported.archive_member = "nested/Game.sfc";
        const auto id = library.add(imported).id;
        auto selected = *library.game(id);
        const auto original = selected;
        selected.core = argv[3];
        const auto screenshot = directory.path / "ZIP game screenshot.bmp";
        selected.runner_flags = "--frames 4 --screenshot \"" + screenshot.string() + "\"";
        library.update(selected);
        const auto saved = *library.game(id);
        require(saved.core == selected.core && saved.path == original.path && saved.archive_member == original.archive_member,
                "Changing core lost the selected ROM or archive");
        require(saved.save_id == original.save_id && saved.save_name == original.save_name,
                "Changing core lost the game's save identity");
        require(saved.runner_flags == selected.runner_flags, "Extra runner flags were not saved");
        // Reuse the cached need_fullpath=true result: it must not reject a
        // single-file cartridge after a successful first probe.
        rom_archive::validate_core(argv[3], directory.path / "core-info", "snes");
        bool rejected = false;
        try
        {
            rom_archive::validate_core(argv[3], directory.path / "core-info", "psx");
        }
        catch (const std::exception&)
        {
            rejected = true;
        }
        require(rejected, "A file-based disc core must still require unpacked content");
        std::ostringstream diagnostics;
        GameProcess process({HomeLogLevel::Info, &diagnostics});
        auto wait_for_exit = [&]
        {
            const auto deadline = SDL_GetTicks() + 10000;
            while (SDL_GetTicks() < deadline)
            {
                if (const auto status = process.poll())
                {
                    return *status;
                }
                SDL_Delay(5);
            }
            throw std::runtime_error("Runner did not exit: " + process.output());
        };
        const std::vector<std::string> arguments{"--no-audio", "--data-dir", directory.path.string()};
        process.start(argv[1], saved, arguments);
        require(wait_for_exit() == 0 && process.ready(), "File-based core did not load the extracted ROM");
        require(fs::is_regular_file(screenshot), "Quoted screenshot path did not reach the runner as one argument");
        require(fs::is_regular_file(zip), "Playing a ZIP changed the original archive");
        const auto cached = directory.path / ".cache/cabinet" / saved.save_id / "Game.sfc";
        require(fs::is_regular_file(cached) && diagnostics.str().find(cached.string()) != std::string::npos,
                "Runner did not use the cached ROM path");
        const auto manifest_path = directory.path / "saves/snes" / saved.save_name / "cabinet-game.txt";
        require(fs::is_regular_file(manifest_path), "Cache miss used the wrong save directory");
        const auto old_time = fs::file_time_type::clock::now() - std::chrono::hours(24);
        fs::last_write_time(cached, old_time);
        fs::rename(zip, directory.path / "offline.zip");
        fs::remove(manifest_path);
        process.start(argv[1], saved, arguments);
        require(wait_for_exit() == 0 && process.ready(), "File-based core did not launch with the ZIP offline");
        require(fs::is_regular_file(manifest_path), "Cache hit used a different save directory");
        require(fs::last_write_time(cached) > old_time, "Cache hit did not refresh the ROM's last-use time");
        auto relinked = saved;
        relinked.path = (directory.path / "replacement.zip").string();
        process.start(argv[1], saved, arguments);
        process.source_changed(saved, relinked);
        require(fs::is_regular_file(cached), "Relinking removed the cached ROM during preparation");
        require(wait_for_exit() == 0 && !fs::exists(cached), "Relinking did not discard the ROM after the runner exited");
        process.start(argv[1], saved, arguments);
        require(wait_for_exit() != 0 && process.missing_source(), "Cache miss with offline ZIP did not request relocation");
        std::ofstream(zip) << "broken archive";
        process.start(argv[1], saved, arguments);
        require(wait_for_exit() != 0 && !process.missing_source() && !fs::exists(cached),
                "Corrupt ZIP prompted relocation or published a cached ROM");
        fs::rename(directory.path / "offline.zip", zip);
        const auto cache_root = cached.parent_path().parent_path();
        fs::remove(cache_root);
        std::ofstream(cache_root) << "cache unavailable";
        process.start(argv[1], saved, arguments);
        require(wait_for_exit() == 0 && process.ready(), "Unavailable cache prevented launching from a readable ZIP");
        selected.core = argv[2];
        selected.runner_flags.clear();
        library.update(selected);
        require(library.game(id)->core == selected.core, "Switching back to a memory core failed");
        require(library.game(id)->runner_flags.empty(), "Clearing extra runner flags did not persist");
        const auto custom_zip = directory.path / "custom.zip";
        std::ofstream(custom_zip) << "Core-managed archive fixture";
        const auto custom_id = library.add({0, custom_zip.string(), "Custom archive", "generic", argv[2]}).id;
        auto custom = *library.game(custom_id);
        require(custom.runner_flags.empty(), "Extra runner flags leaked to another game");
        custom.title = "Renamed custom archive";
        library.update(custom);
        process.start(argv[1], *library.game(custom_id),
                      {"--frames", "4", "--no-audio", "--data-dir", directory.path.string()});
        require(wait_for_exit() == 0 && process.ready(), "Custom ZIP was not passed directly to its core");
        require(custom.archive_member.empty() && fs::is_regular_file(custom_zip), "Custom ZIP was treated as an extracted import");
        SDL_Quit();
        std::cout << "ZIP core selection, cached launches, and offline handling passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
