#pragma once

#include <libretro.h>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

struct RunnerOptions;
class SaveManager;

struct GameFiles
{
    std::filesystem::path game_config_dir, save_directory;
    std::string storage_system, save_name, core_name, default_title;
};

struct GameContent
{
    std::unique_ptr<char[]> data;
    std::size_t size = 0;
    std::string hash;
};

GameContent read_game_content(const std::filesystem::path& path);
std::string file_fingerprint(std::FILE* file, const std::filesystem::path& path);
GameFiles prepare_game_files(SaveManager& saves, const RunnerOptions& options, const std::filesystem::path& data_dir,
                             const std::string& input_system, const std::string& core_path, const std::string& rom_path,
                             const retro_system_info& info, const std::string& content_hash);
