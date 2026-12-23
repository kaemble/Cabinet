#include "appimage_update.h"
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <sys/file.h>
#include <unistd.h>

using nlohmann::json;
using appimage_update::select_release;

static void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

static json asset(const std::string& preset, const std::string& digest)
{
    const auto name = "Cabinet-" + preset + ".AppImage";
    return {{"name", name}, {"state", "uploaded"},
            {"browser_download_url", "https://github.com/kaemble/Cabinet/releases/download/v0.10.0/" + name},
            {"digest", "sha256:" + digest}, {"size", 12345u}};
}

static bool rejects_invalid_asset(const json& release)
{
    try
    {
        select_release(release.dump(), "v0.9.2", "ArmadaOS");
    }
    catch (const std::exception&)
    {
        return true;
    }
    return false;
}

static void test_update_lock()
{
    char directory[] = "/tmp/cabinet-update-XXXXXX";
    require(mkdtemp(directory) != nullptr, "Cannot create test directory");
    const std::filesystem::path folder(directory);
    const auto path = folder / ".cabinet-update.lock";
    const int fd = open(path.c_str(), O_CREAT | O_RDWR, 0600);
    require(fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0, "Cannot acquire test lock");
    bool blocked = false;
    try
    {
        appimage_update::install({folder / "Cabinet.AppImage", "x86_64"}, {}, {});
    }
    catch (const std::runtime_error& error)
    {
        blocked = std::string_view(error.what()).find("locked") != std::string_view::npos;
    }
    close(fd);
    std::filesystem::remove(path);
    std::filesystem::remove(folder);
    require(blocked, "Another updater must be blocked before accessing the image");
}

int main()
{
    try
    {
        test_update_lock();
        const std::string digest(64, 'a');
        json release{{"tag_name", "v0.10.0"}, {"draft", false}, {"prerelease", false},
                     {"assets", {asset("aarch64", std::string(64, 'b')), asset("ArmadaOS", digest)}}};
        const auto selected = select_release(release.dump(), "v0.9.2", "ArmadaOS");
        require(selected && selected->tag == "v0.10.0" && selected->checksum == digest && selected->size == 12345,
                "A newer release must match the exact preset and its metadata");
        require(!select_release(release.dump(), "v0.9.2", "x86_64"), "A missing preset must not select another image");
        require(!select_release(release.dump(), "v0.10.0", "ArmadaOS"), "The installed version must not reinstall");
        require(!select_release(release.dump(), "v0.11.0", "ArmadaOS"), "An older version must not install");
        release["prerelease"] = true;
        require(!select_release(release.dump(), "v0.9.2", "ArmadaOS"), "Prereleases must not install");
        release["prerelease"] = false;
        release["assets"][1]["digest"] = nullptr;
        require(rejects_invalid_asset(release), "An asset without a digest must be rejected");
        release["assets"][1]["digest"] = "sha256:" + digest;
        release["assets"][1]["browser_download_url"] = "https://example.com/Cabinet-ArmadaOS.AppImage";
        require(rejects_invalid_asset(release), "The asset URL must identify the matching Cabinet release");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
