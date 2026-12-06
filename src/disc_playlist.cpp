#include "disc_playlist.h"
#include "system_catalog.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace disc_playlist
{
bool supports(const std::string& system)
{
    return system == "psx" || system == "ps2" || system == "dc" || system == "gc";
}

bool is_playlist(const fs::path& path)
{
    return SDL_strcasecmp(path.extension().string().c_str(), ".m3u") == 0;
}

bool is_image(const fs::path& path, const std::string& system)
{
    if (!supports(system))
    {
        return false;
    }
    const auto extension = path.extension().string();
    const auto candidates = identify_systems(path);
    for (const char* excluded : {".m3u", ".elf", ".dol", ".exe", ".psexe", ".irx", ".gs", ".acgame"})
    {
        if (SDL_strcasecmp(extension.c_str(), excluded) == 0)
        {
            return false;
        }
    }
    return std::ranges::find(candidates, system_index(system)) != candidates.end();
}

bool contains(const std::vector<fs::path>& discs, const fs::path& path)
{
    return std::ranges::any_of(discs, [&](const auto& disc)
    {
        std::error_code error;
        return disc == path || fs::equivalent(disc, path, error);
    });
}

static std::vector<fs::path> read(const fs::path& content)
{
    if (!is_playlist(content))
    {
        return content.empty() ? std::vector<fs::path>{} : std::vector<fs::path>{content};
    }
    std::ifstream in(content, std::ios::binary);
    if (!in)
    {
        throw std::runtime_error("Cannot read playlist: " + content.string());
    }
    std::vector<fs::path> discs;
    std::string line;
    bool first = true;
    while (std::getline(in, line))
    {
        if (first && line.starts_with("\xef\xbb\xbf"))
        {
            line.erase(0, 3);
        }
        first = false;
        auto begin = line.find_first_not_of(" \t\r");
        if (begin == std::string::npos || line[begin] == '#')
        {
            continue;
        }
        if (const auto label = line.find('|', begin); label != std::string::npos)
        {
            line.resize(label);
        }
        auto end = line.find_last_not_of(" \t\r");
        if (end != std::string::npos && end > begin && line[begin] == '"' && line[end] == '"')
        {
            ++begin;
            --end;
        }
        if (end != std::string::npos && end >= begin)
        {
            discs.push_back(content.parent_path() / line.substr(begin, end - begin + 1));
        }
    }
    if (in.bad() || discs.empty())
    {
        throw std::runtime_error("Cannot read disc entries from playlist: " + content.string());
    }
    return discs;
}

std::vector<fs::path> files(const fs::path& content, const std::vector<fs::path>& added)
{
    auto discs = read(content);
    for (const auto& disc : added)
    {
        if (!contains(discs, disc))
        {
            discs.push_back(disc);
        }
    }
    return discs;
}

fs::path prepare(const fs::path& content, const std::vector<fs::path>& discs)
{
    auto pattern = (fs::temp_directory_path() / "cabinet-discs-XXXXXX").string();
    if (!mkdtemp(pattern.data()))
    {
        throw std::runtime_error("Cannot create temporary disc playlist directory");
    }
    const fs::path directory(pattern);
    try
    {
        auto playlist = directory / content.filename();
        playlist.replace_extension(".m3u");
        std::ofstream out(playlist, std::ios::binary);
        for (const auto& disc : discs)
        {
            const auto path = fs::absolute(disc).string();
            if (path.find_first_of("\r\n|") != std::string::npos)
            {
                throw std::runtime_error("This disc path cannot be written to an M3U playlist: " + path);
            }
            out << path << '\n';
        }
        out.close();
        if (!out)
        {
            throw std::runtime_error("Cannot write disc playlist: " + playlist.string());
        }
        return playlist;
    }
    catch (...)
    {
        std::error_code error;
        fs::remove_all(directory, error);
        throw;
    }
}
}
