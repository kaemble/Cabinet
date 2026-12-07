#pragma once
#include <cstddef>
#include <cstdio>
#include <libretro.h>
#include "save_storage.h"
#include "playtime.h"
#include <filesystem>
#include <future>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <optional>
#include <sys/stat.h>

// Non-owning entry points, used synchronously while the core is loaded.
struct SaveCore
{
    decltype(&retro_get_memory_data) get_memory_data;
    decltype(&retro_get_memory_size) get_memory_size;
    decltype(&retro_serialize_size) serialize_size;
    decltype(&retro_serialize) serialize;
    decltype(&retro_unserialize) unserialize;
};

// The runner must pause if restoring the pre-load snapshot also fails.
class StateRecoveryError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

class SaveManager
{
public:
    SaveManager() = default;
    SaveManager(const SaveManager&) = delete;
    SaveManager& operator=(const SaveManager&) = delete;

    static constexpr std::size_t max_state_size = 512 * 1024 * 1024;
    std::string directory;
    std::filesystem::path state_path, battery_path;
    save_storage::Metadata metadata;
    Playtime playtime;
    bool battery_ready = false;

    void open_core_binary(const std::filesystem::path& path);
    void verify_core_binary() const;
    void set_state_directory(std::filesystem::path path);
    bool has_state();
    void write_playtime();
    void battery(const SaveCore& core, bool load);
    // Poll before queuing another snapshot. The worker can update the save caches until it finishes.
    bool autosave_ready();
    void queue_battery_save(const SaveCore& core);
    void queue_playtime_save();
    void finish_autosave();
    std::vector<char> capture_state(const SaveCore& core) const;
    void save_state(const SaveCore& core);
    void load_state(const SaveCore& core, const std::filesystem::path& source = {});

private:
    struct CloseFile
    {
        void operator()(std::FILE* file) const
        {
            std::fclose(file);
        }
    };
    struct BatteryRegion
    {
        std::filesystem::path path;
        std::span<char> memory;
    };
    using BatterySnapshot = std::vector<std::pair<std::filesystem::path, std::vector<char>>>;

    BatteryRegion battery_region(const SaveCore& core, unsigned region) const;
    BatterySnapshot capture_battery(const SaveCore& core) const;
    void write_battery(BatterySnapshot snapshot);
    void write_playtime_snapshot(const std::filesystem::path& path, save_storage::Metadata snapshot);
    void resolve_state_slot();
    std::filesystem::path core_path, state_directory;
    std::unique_ptr<std::FILE, CloseFile> core_file;
    struct stat core_file_status{};
    std::string core_hash;
    bool state_manifest_written = false;
    std::map<std::filesystem::path, std::vector<char>> saved_memory;
    std::optional<save_storage::Metadata> written_metadata;
    // Destroy the future before the worker's caches.
    std::future<void> autosave;
};
