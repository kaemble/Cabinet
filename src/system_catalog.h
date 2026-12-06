#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

struct SystemInfo
{
    std::string id, name, short_name, core, core_name;
    std::vector<std::string> extensions;
    bool memory_content = false;
    bool default_for_core = true;
    std::string_view alternate_core{};
};
const std::vector<SystemInfo>& systems();
int system_index(std::string_view id);
std::vector<int> identify_systems(const std::filesystem::path& path);
std::string infer_system(const std::filesystem::path& rom, const std::filesystem::path& core);
std::string system_display_name(std::string_view id);
