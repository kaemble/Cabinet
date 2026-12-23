#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <sys/stat.h>

namespace appimage_update
{
inline constexpr int restart_exit_code = 42;

struct Image
{
    std::filesystem::path path;
    std::string preset;
    struct stat original{};
};

struct Release
{
    std::string tag, url, checksum;
    std::uint64_t size;
};

std::optional<Image> current_image();
std::optional<Release> select_release(std::string_view json, std::string_view current_tag, std::string_view preset);
std::optional<Release> check(const Image& image, std::stop_token stop);
bool install(const Image& image, const Release& release, std::stop_token stop);
}
