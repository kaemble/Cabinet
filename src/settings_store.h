#pragma once
#include "runner_options.h"
#include <filesystem>

struct SettingsSnapshot
{
    RunnerOptions values;
    bool game_config = false;
};

namespace settings_store
{
void read_global(RunnerOptions& options);
void read_system(const std::string& system, RunnerOptions& options);
void read_game(const std::filesystem::path& file, RunnerOptions& options);
void write_global(const std::filesystem::path& config, const SettingsSnapshot& snapshot,
                  const SettingsSnapshot* baseline = nullptr);
void write_system(const std::filesystem::path& config, const std::string& system, const SettingsSnapshot& snapshot,
                  const SettingsSnapshot* baseline = nullptr);
void write_game(const std::filesystem::path& directory, const SettingsSnapshot& snapshot,
                const SettingsSnapshot* baseline = nullptr, bool copy = false);
}
