#pragma once
#include <cstdint>
#include <filesystem>

struct Game;

namespace rom_cache
{
struct PreparedRom
{
    std::filesystem::path path;
    std::filesystem::path temporary_directory;
};

bool uses_extraction(const Game& game);
std::filesystem::path find(const Game& game);
PreparedRom prepare(const Game& game);
void trim(std::uintmax_t limit_bytes);
void invalidate(const Game& game);
}
