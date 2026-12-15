#include "save_manager.h"
#include "runner_game_files.h"
#include <cstddef>
#include <array>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <algorithm>
#include <iostream>
#include <system_error>
#include <unistd.h>

namespace fs = std::filesystem;

void SaveManager::open_core_binary(const fs::path& path)
{
    core_path = path;
    core_file.reset(std::fopen(path.c_str(), "rbe"));
    if (!core_file || fstat(fileno(core_file.get()), &core_file_status) != 0)
    {
        throw std::runtime_error("Cannot open core for save-state fingerprinting: " + path.string());
    }
}

static bool same_core_binary(const struct stat& a, const struct stat& b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec;
}

void SaveManager::verify_core_binary() const
{
    struct stat status{};
    if (stat(core_path.c_str(), &status) != 0 || !same_core_binary(status, core_file_status))
    {
        throw std::runtime_error("Core binary changed while loading: " + core_path.string());
    }
}

void SaveManager::set_state_directory(fs::path path)
{
    state_directory = std::move(path);
}

void SaveManager::resolve_state_slot()
{
    if (!core_file)
    {
        return;
    }
    auto verify_file = [&]
    {
        struct stat status{};
        if (fstat(fileno(core_file.get()), &status) != 0 || !same_core_binary(status, core_file_status))
        {
            throw std::runtime_error("Core binary changed during this session. Restart the game to use save states.");
        }
    };
    verify_file();
    auto hash = file_fingerprint(core_file.get(), core_path);
    verify_file();
    if (!state_directory.empty())
    {
        state_path = state_directory / core_path.stem() / (hash + ".state");
    }
    core_hash = std::move(hash);
    core_file.reset();
}

bool SaveManager::has_state()
{
    resolve_state_slot();
    return fs::exists(state_path);
}

void SaveManager::write_playtime()
{
    finish_autosave();
    metadata["playtime"] = std::to_string(playtime.seconds);
    write_playtime_snapshot(fs::path(directory) / "cabinet-game.txt", metadata);
}

void SaveManager::write_playtime_snapshot(const fs::path& path, save_storage::Metadata snapshot)
{
    if (written_metadata && *written_metadata == snapshot)
    {
        return;
    }
    if (written_metadata || !fs::is_regular_file(path) || save_storage::read(path) != snapshot)
    {
        save_storage::write(path, snapshot, true);
    }
    written_metadata = std::move(snapshot);
}

SaveManager::BatteryRegion SaveManager::battery_region(const SaveCore& core, unsigned region) const
{
    const auto size = core.get_memory_size(region);
    auto* memory = static_cast<char*>(core.get_memory_data(region));
    if (!size || !memory)
    {
        return {};
    }
    auto path = battery_path;
    path += (region == RETRO_MEMORY_RTC) ? ".rtc" : ".srm";
    return {std::move(path), {memory, size}};
}

SaveManager::BatterySnapshot SaveManager::capture_battery(const SaveCore& core) const
{
    BatterySnapshot snapshot;
    if (battery_path.empty())
    {
        return snapshot;
    }
    for (auto region : {RETRO_MEMORY_SAVE_RAM, RETRO_MEMORY_RTC})
    {
        auto [path, memory] = battery_region(core, region);
        if (memory.empty())
        {
            continue;
        }
        const auto previous = saved_memory.find(path);
        if (previous != saved_memory.end() && std::ranges::equal(previous->second, memory))
        {
            continue;
        }
        snapshot.emplace_back(std::move(path), std::vector<char>(memory.begin(), memory.end()));
    }
    return snapshot;
}

void SaveManager::write_battery(BatterySnapshot snapshot)
{
    for (auto& [path, bytes] : snapshot)
    {
        const StagedFile file(path);
        std::ofstream output(file.path(), std::ios::binary);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();
        if (!output)
        {
            throw std::runtime_error("Cannot write battery save: " + path.string());
        }
        save_storage::commit_with_backup(file.path(), path);
        saved_memory[path] = std::move(bytes);
    }
}

static int rename_to_reserved_path(const fs::path& source, const std::string& destination)
{
    // Reserve the name before using ordinary rename so another launch cannot claim it.
    const int reservation = open(destination.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (reservation < 0)
    {
        return errno;
    }
    const int error = std::rename(source.c_str(), destination.c_str()) == 0 ? 0 : errno;
    if (error)
    {
        // NFS may report a failed rename after the server moved the file.
        struct stat reserved{}, current{};
        if (fstat(reservation, &reserved) == 0 && lstat(destination.c_str(), &current) == 0 &&
            reserved.st_dev == current.st_dev && reserved.st_ino == current.st_ino)
        {
            unlink(destination.c_str());
        }
    }
    close(reservation);
    return error;
}

static void stash_rejected_sram(const fs::path& path)
{
    const auto base = path.string() + ".rejected";
    bool reserve_destination = false;
    for (std::size_t index = 0;; ++index)
    {
        const auto destination = index ? base + "." + std::to_string(index) : base;
        int error = 0;
        if (!reserve_destination &&
            renameat2(AT_FDCWD, path.c_str(), AT_FDCWD, destination.c_str(), RENAME_NOREPLACE) != 0)
        {
            error = errno;
            reserve_destination = (error == EINVAL || error == EOPNOTSUPP || error == ENOSYS);
        }
        if (reserve_destination)
        {
            error = rename_to_reserved_path(path, destination);
        }
        if (!error)
        {
            std::cerr << "Cabinet: Moved incompatible battery save to " << destination << '\n';
            return;
        }
        if (error == ENOENT)
        {
            return;
        }
        if (error != EEXIST)
        {
            throw std::system_error(error, std::generic_category(), "Cannot stash incompatible battery save: " + path.string());
        }
    }
}

void SaveManager::battery(const SaveCore& core, bool load)
{
    finish_autosave();
    if (battery_path.empty())
    {
        return;
    }
    if (!load)
    {
        write_battery(capture_battery(core));
        return;
    }
    for (auto region : {RETRO_MEMORY_SAVE_RAM, RETRO_MEMORY_RTC})
    {
        const auto [path, memory] = battery_region(core, region);
        if (memory.empty())
        {
            continue;
        }
        std::error_code error;
        const auto saved_size = fs::file_size(path, error);
        if (error == std::errc::no_such_file_or_directory)
        {
            continue;
        }
        if (error)
        {
            throw fs::filesystem_error("Cannot get battery save size", path, error);
        }
        // Preserve the core's erased-memory value beyond the loaded SRAM.
        if (!saved_size || saved_size > memory.size() ||
            (region == RETRO_MEMORY_RTC && saved_size != memory.size()))
        {
            if (region == RETRO_MEMORY_RTC)
            {
                throw std::runtime_error("Battery save size differs from core memory: " + path.string());
            }
            stash_rejected_sram(path);
            saved_memory.erase(path);
            continue;
        }
        std::vector<char> bytes(static_cast<std::size_t>(saved_size));
        std::ifstream input(path, std::ios::binary);
        if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
        {
            throw std::runtime_error("Cannot read battery save: " + path.string());
        }
        std::memcpy(memory.data(), bytes.data(), bytes.size());
        saved_memory[path] = std::move(bytes);
    }
    battery_ready = true;
}

bool SaveManager::autosave_ready()
{
    if (autosave.valid() && autosave.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        return false;
    }
    finish_autosave();
    return true;
}

void SaveManager::queue_battery_save(const SaveCore& core)
{
    assert(!autosave.valid());
    auto snapshot = capture_battery(core);
    if (!snapshot.empty())
    {
        autosave = std::async(std::launch::async, [this, snapshot = std::move(snapshot)]() mutable
        {
            write_battery(std::move(snapshot));
        });
    }
}

void SaveManager::queue_playtime_save()
{
    assert(!autosave.valid());
    metadata["playtime"] = std::to_string(playtime.seconds);
    if (!written_metadata || *written_metadata != metadata)
    {
        autosave = std::async(std::launch::async,
                              [this, path = fs::path(directory) / "cabinet-game.txt", snapshot = metadata]() mutable
        {
            write_playtime_snapshot(path, std::move(snapshot));
        });
    }
}

void SaveManager::finish_autosave()
{
    if (autosave.valid())
    {
        autosave.get();
    }
}

std::vector<char> SaveManager::capture_state(const SaveCore& core) const
{
    const std::size_t size = core.serialize_size();
    // Zero can mean the core has not finished starting, rather than that it
    // never supports states. Leave both actions available for a later retry.
    if (!size)
    {
        throw std::runtime_error("Core cannot save state right now; resume the game and try again");
    }
    if (size > max_state_size)
    {
        throw std::runtime_error("Save state exceeds the 512 MiB limit");
    }
    std::vector<char> data(size);
    if (!core.serialize(data.data(), data.size()))
    {
        throw std::runtime_error("Core could not save state");
    }
    return data;
}
void SaveManager::save_state(const SaveCore& core)
{
    finish_autosave();
    resolve_state_slot();
    auto data = capture_state(core);
    auto state_metadata = metadata;
    if (!core_hash.empty())
    {
        state_metadata["core_hash"] = core_hash;
        state_metadata["core_hash_algorithm"] = "fnv1a64";
    }
    if (!state_directory.empty() && !state_manifest_written)
    {
        save_storage::write(state_directory / "cabinet-game.txt", state_metadata);
        state_manifest_written = true;
    }
    fs::create_directories(state_path.parent_path());
    fs::path temporary = state_path;
    temporary += ".tmp";
    try
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write("CABST001", 8);
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
        file.close();
        if (!file)
        {
            throw std::runtime_error("Could not write save state");
        }
        if (fs::is_regular_file(state_path))
        {
            save_storage::backup(state_path.string() + ".txt");
        }
        save_storage::commit_with_backup(temporary, state_path);
    }
    catch (...)
    {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw;
    }
    if (!state_metadata.empty())
    {
        state_metadata["kind"] = "save-state";
        state_metadata["timestamp"] = std::to_string(std::time(nullptr));
        save_storage::write(state_path.string() + ".txt", state_metadata);
    }
}
void SaveManager::load_state(const SaveCore& core, const fs::path& source)
{
    finish_autosave();
    resolve_state_slot();
    const auto path = source.empty() ? state_path : source;
    auto sidecar = fs::path(path.string() + ".txt");
    if (path.extension() == ".bak" && !fs::exists(sidecar))
    {
        auto original = path;
        original.replace_extension();
        sidecar = original.string() + ".txt.bak";
    }
    const auto state_metadata = save_storage::read(sidecar);
    const auto stored_hash = metadata.find("core_hash");
    const auto& hash = core_hash.empty() && stored_hash != metadata.end() ? stored_hash->second : core_hash;
    if (!hash.empty() && state_metadata.contains("core_hash") && state_metadata.at("core_hash") != hash)
    {
        throw std::runtime_error("Save state belongs to a different core binary");
    }
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
    {
        throw std::runtime_error("Save state not found");
    }
    const auto size = file.tellg();
    if (size <= 8 || size > static_cast<std::streamoff>(max_state_size + 8))
    {
        throw std::runtime_error("Invalid save state");
    }
    file.seekg(0);
    std::array<char, 8> magic{};
    file.read(magic.data(), 8);
    if (std::string(magic.data(), 8) != "CABST001")
    {
        throw std::runtime_error("Invalid save-state header");
    }
    std::vector<char> data(static_cast<std::size_t>(size) - 8);
    file.read(data.data(), static_cast<std::streamsize>(data.size()));
    if (!file)
    {
        throw std::runtime_error("Could not read save state");
    }
    // Some cores mutate state before rejecting input; retain a rollback snapshot.
    auto previous = capture_state(core);
    if (!core.unserialize(data.data(), data.size()))
    {
        if (!core.unserialize(previous.data(), previous.size()))
        {
            throw StateRecoveryError("Load failed; reset the game before resuming");
        }
        throw std::runtime_error("Core rejected save state; progress restored");
    }
}
