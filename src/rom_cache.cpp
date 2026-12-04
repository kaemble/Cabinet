#include "rom_cache.h"
#include "disc_playlist.h"
#include "library.h"
#include "rom_archive.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace rom_cache
{
namespace
{
fs::path root()
{
    const char* home = SDL_getenv("HOME");
    return home && *home ? fs::path(home) / ".cache/cabinet" : fs::path{};
}

bool is_save_id(const std::string& id)
{
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

fs::path entry_for(const Game& game)
{
    const auto cache = root();
    return cache.empty() || !is_save_id(game.save_id) ? fs::path{} : cache / game.save_id;
}

void touch(const fs::path& rom)
{
    // Set the last-use time explicitly since filesystems may suppress atime updates.
    std::error_code error;
    fs::last_write_time(rom, fs::file_time_type::clock::now(), error);
}
}

bool uses_extraction(const Game& game)
{
    return game.system != "generic" && rom_archive::is_zip(game.path) &&
           (game.disc_order.empty() || !disc_playlist::supports(game.system));
}

fs::path find(const Game& game)
{
    if (game.archive_member.empty() || !uses_extraction(game))
    {
        return {};
    }
    const auto entry = entry_for(game);
    std::error_code error;
    if (entry.empty() || !fs::is_directory(fs::symlink_status(entry, error)))
    {
        return {};
    }
    const auto rom = entry / fs::path(game.archive_member).filename();
    if (!fs::is_regular_file(fs::symlink_status(rom, error)))
    {
        return {};
    }
    const auto size = fs::file_size(rom, error);
    return !error && size > 0 && access(rom.c_str(), R_OK) == 0 ? rom : fs::path{};
}

PreparedRom prepare(const Game& game)
{
    if (const auto cached = find(game); !cached.empty())
    {
        touch(cached);
        return {cached, {}};
    }
    const auto name = fs::path(game.archive_member).filename();
    const auto entry = entry_for(game);
    std::error_code error;
    if (!entry.empty())
    {
        fs::create_directories(entry.parent_path(), error);
        if (!error)
        {
            try
            {
                const auto staging = rom_archive::extract(game.path, game.archive_member, entry.parent_path());
                touch(staging / name);
                fs::rename(staging, entry, error);
                if (!error)
                {
                    return {entry / name, {}};
                }
                if (const auto cached = find(game); !cached.empty())
                {
                    fs::remove_all(staging, error);
                    touch(cached);
                    return {cached, {}};
                }
                return {staging / name, staging};
            }
            catch (const rom_archive::ExtractionWriteError&)
            {
            }
        }
    }
    const auto temporary = rom_archive::extract(game.path, game.archive_member);
    return {temporary / name, temporary};
}

void trim(std::uintmax_t limit_bytes)
{
    const auto cache = root();
    if (cache.empty())
    {
        return;
    }
    struct Entry
    {
        fs::path directory;
        fs::file_time_type last_used;
        std::uintmax_t size;
    };
    std::vector<Entry> entries;
    std::uintmax_t total = 0;
    std::error_code error;
    for (fs::directory_iterator dir(cache, error), end; dir != end; dir.increment(error))
    {
        if (!is_save_id(dir->path().filename().string()) || !fs::is_directory(dir->symlink_status(error)))
        {
            continue;
        }
        std::uintmax_t size = 0;
        auto last_used = fs::file_time_type::min();
        for (fs::directory_iterator file(dir->path(), error); file != end; file.increment(error))
        {
            if (fs::is_regular_file(file->symlink_status(error)))
            {
                const auto bytes = file->file_size(error);
                if (!error)
                {
                    size += bytes;
                    const auto used = file->last_write_time(error);
                    if (!error)
                    {
                        last_used = std::max(last_used, used);
                    }
                }
            }
        }
        total += size;
        entries.push_back({dir->path(), last_used, size});
    }
    if (total <= limit_bytes)
    {
        return;
    }
    std::ranges::sort(entries, {}, &Entry::last_used);
    for (const auto& entry : entries)
    {
        fs::remove_all(entry.directory, error);
        if (!error)
        {
            total -= entry.size;
            if (total <= limit_bytes)
            {
                break;
            }
        }
    }
}

void invalidate(const Game& game)
{
    if (const auto entry = entry_for(game); !entry.empty())
    {
        std::error_code error;
        fs::remove_all(entry, error);
    }
}
}
