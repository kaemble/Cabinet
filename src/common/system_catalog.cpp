#include "system_catalog.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cctype>

namespace fs = std::filesystem;

namespace
{
std::string lower(std::string text)
{
    for (char& character : text)
    {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return text;
}

std::string normalized_extension(const fs::path& path)
{
    auto extension = lower(path.extension().string());
    return extension.erase(0, 1);
}

std::vector<int> systems_for_extension(std::string_view extension)
{
    std::vector<int> result;
    for (std::size_t i = 0; i < systems().size(); ++i)
    {
        const auto& exts = systems()[i].extensions;
        if (std::ranges::find(exts, extension) != exts.end())
        {
            result.push_back(static_cast<int>(i));
        }
    }
    return result;
}
}

const std::vector<SystemInfo>& systems()
{
    static const std::vector<SystemInfo> catalog = []
    {
        std::vector<SystemInfo> entries{
            {"gb", "Game Boy/Color", "GB / GBC", "gambatte", "Gambatte", {"gb", "gbc", "dmg"}, true},
            {"dc", "Sega Dreamcast", "DC", "flycast", "Flycast", {"gdi", "cdi", "chd", "cue", "m3u", "elf"}},
            {"gba", "Game Boy Advance", "GBA", "mgba", "mGBA", {"gba"}, true},
            {"gc",
             "GameCube",
             "GC",
             "dolphin",
             "Dolphin",
             {"iso", "gcm", "rvz", "gcz", "ciso", "wia", "tgc", "elf", "dol", "m3u"}},
            {"wii",
             "Nintendo Wii",
             "Wii",
             "dolphin",
             "Dolphin",
             {"iso", "rvz", "wbfs", "wad", "ciso", "gcz", "wia", "elf", "dol", "m3u"}, false, false},
            {"xbox", "Microsoft Xbox", "Xbox", "hakux-lr", "hakuX-lr", {"iso", "chd"}},
            {"gg", "Game Gear", "GG", "picodrive", "PicoDrive", {"gg"}, true, false},
            {"nes", "Nintendo Entertainment System", "NES", "fceumm", "FCEUmm", {"nes", "fds", "unf", "unif"}, true},
            {"n64",
             "Nintendo 64",
             "N64",
             "mupen64plus_next",
             "Mupen64Plus-Next",
             {"n64", "z64", "v64", "bin", "u1"},
             true},
            {"3ds",
             "Nintendo 3DS",
             "3DS",
             "azahar",
             "Azahar",
             {"3ds", "3dsx", "app", "axf", "cci", "cxi", "elf", "z3dsx", "zcci", "zcxi"}},
            {"nds", "Nintendo DS", "NDS", "melondsds", "melonDS DS", {"nds", "ids", "dsi"}, true},
            {"md", "Sega Genesis/Mega Drive", "MD", "picodrive", "PicoDrive",
             {"md", "gen", "smd", "bin", "rom"}, true, true, "blastem"},
            {"sms", "Sega Master System", "SMS", "picodrive", "PicoDrive", {"sms"}, true, false},
            {"saturn",
             "Sega Saturn",
             "SAT",
             "mednafen_saturn",
             "Beetle Saturn",
             {"cue", "ccd", "chd", "toc", "m3u"}},
            {"psp", "Sony PSP", "PSP", "ppsspp", "PPSSPP", {"iso", "cso", "pbp", "chd", "elf", "prx"}},
            {"psx",
             "Sony PlayStation",
             "PS1",
             "swanstation",
             "SwanStation",
             {"cue", "chd", "m3u", "pbp", "bin", "img", "iso", "ecm", "mds", "exe", "psexe"}},
#if defined(__aarch64__)
            {"ps2",
             "Sony PlayStation 2",
             "PS2",
             "armsx2",
             "ARMSX2",
             {"elf", "iso", "ciso", "chd", "cso", "zso", "bin", "mdf", "nrg", "dump", "gz", "img", "irx", "m3u"},
             false, true, "pcee2"},
#else
            {"ps2",
             "Sony PlayStation 2",
             "PS2",
             "pcee2",
             "PCEE2",
             {"iso", "chd", "cso", "zso", "gz", "bin", "cue", "mdf", "nrg", "m3u", "elf", "irx", "gs", "acgame"},
             false, true, "armsx2"},
#endif
            {"snes",
             "Super Nintendo",
             "SNES",
             "bsnes",
             "bsnes",
             {"sfc", "smc", "bs"},
             true},
            {"pce",
             "TurboGrafx-16/PC Engine",
             "PCE",
             "mednafen_pce",
             "Mednafen PCE",
             {"pce", "cue", "chd", "sgx", "ccd", "toc", "m3u"}},
        };
        std::sort(entries.begin(), entries.end(),
                  [](const SystemInfo& a, const SystemInfo& b)
                  {
                      return SDL_strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
                  });
        // Keep the custom category last so Home can hide it when empty.
        entries.push_back({"generic", "Others", "Others", "", "", {}});
        return entries;
    }();
    return catalog;
}

int system_index(std::string_view id)
{
    for (std::size_t i = 0; i < systems().size(); ++i)
    {
        if (systems()[i].id == id)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::vector<int> identify_systems(const fs::path& path)
{
    return systems_for_extension(normalized_extension(path));
}

std::string infer_system(const fs::path& rom, const fs::path& core)
{
    constexpr std::string_view suffix = "_libretro";
    const auto stem = lower(core.stem().string());
    auto core_system = systems().end();
    if (stem.ends_with(suffix))
    {
        const auto name = std::string_view(stem).substr(0, stem.size() - suffix.size());
        core_system = std::ranges::find_if(systems(), [&](const SystemInfo& system)
                                          {
                                              return system.default_for_core && !name.empty() &&
                                                     (name == system.core || name == system.alternate_core);
                                          });
    }
    // These PS2 cores also use extensions shared with PSP and other disc systems.
    if (core_system != systems().end() && core_system->id == "ps2")
    {
        return core_system->id;
    }
    const auto extension = normalized_extension(rom);
    const auto candidates = systems_for_extension(extension);
    if (candidates.size() == 1)
    {
        return systems()[candidates.front()].id;
    }
    if (extension == "rvz")
    {
        return "gc";
    }
    if (extension == "cso")
    {
        return "psp";
    }
    return core_system == systems().end() ? "generic" : core_system->id;
}

std::string system_display_name(std::string_view id)
{
    const auto index = system_index(id);
    return index < 0 || systems()[index].id == "generic" ? "Generic" : systems()[index].name;
}
