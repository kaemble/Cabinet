#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace disc_playlist
{
bool supports(const std::string& system);
bool is_image(const std::filesystem::path& path, const std::string& system);
bool is_playlist(const std::filesystem::path& path);
bool contains(const std::vector<std::filesystem::path>& discs, const std::filesystem::path& path);
std::vector<std::filesystem::path> files(const std::filesystem::path& content,
                                         const std::vector<std::filesystem::path>& added = {});
std::filesystem::path prepare(const std::filesystem::path& content, const std::vector<std::filesystem::path>& discs);
}
