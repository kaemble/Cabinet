#include "appimage_update.h"
#include "build_version.h"
#include "home_curl.h"
#include "staged_file.h"
#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <sys/file.h>
#include <unistd.h>

namespace appimage_update
{
namespace
{
namespace fs = std::filesystem;
constexpr char latest_url[] = "https://api.github.com/repos/kaemble/Cabinet/releases/latest";
constexpr char download_base[] = "https://github.com/kaemble/Cabinet/releases/download/";
constexpr std::size_t metadata_limit = 2 * 1024 * 1024;

std::optional<std::array<unsigned int, 3>> version(std::string_view tag)
{
    if (!tag.starts_with('v'))
    {
        return {};
    }
    tag.remove_prefix(1);
    std::array<unsigned int, 3> parts{};
    for (std::size_t i = 0; i < parts.size(); ++i)
    {
        const auto end = tag.data() + tag.size();
        const auto [next, error] = std::from_chars(tag.data(), end, parts[i]);
        if (error != std::errc{} || (next - tag.data() > 1 && tag.front() == '0'))
        {
            return {};
        }
        if (i + 1 == parts.size())
        {
            return next == end ? std::optional{parts} : std::nullopt;
        }
        if (next == end || *next != '.')
        {
            return {};
        }
        tag.remove_prefix(next - tag.data() + 1);
    }
    return {};
}

bool appimage_header(const fs::path& path, std::string_view preset)
{
    std::array<unsigned char, 20> header{};
    std::ifstream file(path, std::ios::binary);
    if (!file.read(reinterpret_cast<char*>(header.data()), header.size()))
    {
        return false;
    }
    const unsigned char machine = preset == "x86_64" ? 62 : 183;
    return header[0] == 0x7f && header[1] == 'E' && header[2] == 'L' && header[3] == 'F' &&
           header[4] == 2 && header[5] == 1 && header[8] == 'A' && header[9] == 'I' && header[10] == 2 &&
           header[18] == machine && header[19] == 0;
}

using Curl = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
Curl request(const char* url, std::stop_token& stop)
{
    Curl curl(initialize_home_curl() == CURLE_OK ? curl_easy_init() : nullptr, curl_easy_cleanup);
    if (!curl)
    {
        throw std::runtime_error("Could not initialize the update connection.");
    }
    curl_easy_setopt(curl.get(), CURLOPT_URL, url);
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "Cabinet-AppImage-Updater");
    if (curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https") != CURLE_OK ||
        curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, "https") != CURLE_OK)
    {
        throw std::runtime_error("Could not require HTTPS for the update connection.");
    }
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME, 20L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &stop);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION,
                     +[](void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int
    {
        return static_cast<const std::stop_token*>(context)->stop_requested();
    });
    return curl;
}

void perform(CURL* curl)
{
    const auto status = curl_easy_perform(curl);
    long response = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response);
    if (status != CURLE_OK || response != 200)
    {
        const auto detail = status == CURLE_OK || response >= 300 ? "HTTP " + std::to_string(response)
                                                                  : std::string(curl_easy_strerror(status));
        throw std::runtime_error("GitHub update request failed (" + detail + ").");
    }
}

void confirm_original(const Image& image)
{
    struct stat current{};
    const auto& original = image.original;
    if (lstat(image.path.c_str(), &current) != 0 || current.st_dev != original.st_dev ||
        current.st_ino != original.st_ino || current.st_ctim.tv_sec != original.st_ctim.tv_sec ||
        current.st_ctim.tv_nsec != original.st_ctim.tv_nsec)
    {
        throw std::runtime_error("The AppImage changed since Cabinet started. Reopen it before updating.");
    }
}

struct Download
{
    std::FILE* file;
    EVP_MD_CTX* hash;
    std::uint64_t remaining;
    bool write_failed = false;
};
}

std::optional<Image> current_image()
{
    const char* path = std::getenv("APPIMAGE");
    const char* preset_env = std::getenv("CABINET_APPIMAGE_PRESET");
    const std::string_view preset = preset_env ? preset_env : "";
    if (!path || !version(cabinet_build::tag) ||
        (preset != "x86_64" && preset != "aarch64" && preset != "ArmadaOS"))
    {
        return {};
    }
    Image image{path, std::string(preset)};
    if (!image.path.is_absolute() || lstat(path, &image.original) != 0 || !S_ISREG(image.original.st_mode) ||
        !appimage_header(image.path, image.preset))
    {
        return {};
    }
    return image;
}

std::optional<Release> select_release(std::string_view json, std::string_view current_tag, std::string_view preset)
{
    const auto release = nlohmann::json::parse(json);
    const auto tag = release.value("tag_name", std::string{});
    const auto installed = version(current_tag);
    const auto latest = version(tag);
    if (!installed || !latest || *latest <= *installed || release.value("draft", true) || release.value("prerelease", true))
    {
        return {};
    }
    const auto filename = "Cabinet-" + std::string(preset) + ".AppImage";
    const auto url = download_base + tag + '/' + filename;
    for (const auto& asset : release.at("assets"))
    {
        if (asset.value("name", std::string{}) != filename || asset.value("state", std::string{}) != "uploaded")
        {
            continue;
        }
        const auto& size = asset.at("size");
        const auto& digest = asset.at("digest");
        if (!size.is_number_unsigned() || size.get<std::uint64_t>() == 0 || !digest.is_string() ||
            asset.value("browser_download_url", std::string{}) != url)
        {
            throw std::runtime_error("The GitHub AppImage has invalid download metadata.");
        }
        auto hash = digest.get<std::string>();
        if (!hash.starts_with("sha256:") || hash.size() != 7 + 64 ||
            hash.find_first_not_of("0123456789abcdef", 7) != std::string::npos)
        {
            throw std::runtime_error("The GitHub AppImage lacks a valid SHA-256 digest.");
        }
        return Release{tag, url, hash.substr(7), size.get<std::uint64_t>()};
    }
    return {};
}

std::optional<Release> check(const Image& image, std::stop_token stop)
{
    auto curl = request(latest_url, stop);
    std::string response;
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION,
                     +[](char* data, std::size_t size, std::size_t count, void* target) -> std::size_t
    {
        const auto bytes = size * count;
        auto& body = *static_cast<std::string*>(target);
        if (bytes > metadata_limit - body.size())
        {
            return 0;
        }
        try
        {
            body.append(data, bytes);
            return bytes;
        }
        catch (...)
        {
            return 0;
        }
    });
    perform(curl.get());
    return select_release(response, cabinet_build::tag, image.preset);
}

bool install(const Image& image, const Release& release, std::stop_token stop)
{
    if (stop.stop_requested())
    {
        return false;
    }
    const auto directory = image.path.parent_path();
    // Keep the same inode across updates. NFS requires write access for an exclusive lock.
    struct UpdateLock
    {
        int fd;
        ~UpdateLock() { close(fd); }
    };
    const UpdateLock lock{open((directory / ".cabinet-update.lock").c_str(),
                               O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)};
    if (lock.fd < 0)
    {
        throw std::system_error(errno, std::generic_category(), "Cannot open the AppImage update lock");
    }
    if (flock(lock.fd, LOCK_EX | LOCK_NB) != 0)
    {
        if (errno == EWOULDBLOCK)
        {
            throw std::runtime_error("The AppImage folder is locked. Close other Cabinet updaters and try again.");
        }
        throw std::system_error(errno, std::generic_category(), "Cannot lock the AppImage folder");
    }
    confirm_original(image);
    StagedFile staged(image.path);
    const auto close_file = [](std::FILE* handle) { std::fclose(handle); };
    std::unique_ptr<std::FILE, decltype(close_file)> file(std::fopen(staged.path().c_str(), "wb"), close_file);
    if (!file)
    {
        throw std::system_error(errno, std::generic_category(), "Cannot create the staged AppImage");
    }
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1)
    {
        throw std::runtime_error("Could not initialize AppImage verification.");
    }
    Download download{file.get(), hash.get(), release.size};
    auto curl = request(release.url.c_str(), stop);
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &download);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION,
                     +[](char* data, std::size_t size, std::size_t count, void* target) -> std::size_t
    {
        const auto bytes = size * count;
        auto& download = *static_cast<Download*>(target);
        if (bytes > download.remaining)
        {
            return 0;
        }
        if (std::fwrite(data, 1, bytes, download.file) != bytes || EVP_DigestUpdate(download.hash, data, bytes) != 1)
        {
            download.write_failed = true;
            return 0;
        }
        download.remaining -= bytes;
        return bytes;
    });
    try
    {
        perform(curl.get());
    }
    catch (...)
    {
        if (stop.stop_requested())
        {
            return false;
        }
        if (download.write_failed)
        {
            throw std::runtime_error("Could not write or verify the AppImage download. Check available disk space.");
        }
        throw;
    }
    std::array<unsigned char, 32> digest{};
    unsigned int digest_size = 0;
    if (download.remaining || EVP_DigestFinal_ex(hash.get(), digest.data(), &digest_size) != 1 ||
        digest_size != digest.size())
    {
        throw std::runtime_error("AppImage download is incomplete or could not be verified.");
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string actual;
    for (const auto byte : digest)
    {
        actual += hex[byte >> 4];
        actual += hex[byte & 15];
    }
    if (actual != release.checksum)
    {
        throw std::runtime_error("The AppImage download did not match GitHub's SHA-256 digest.");
    }
    const int file_fd = fileno(file.get());
    if (std::fflush(file.get()) != 0 || fchmod(file_fd, (image.original.st_mode & 0777) | S_IXUSR) != 0 ||
        fsync(file_fd) != 0 || std::fclose(file.release()) != 0)
    {
        throw std::system_error(errno, std::generic_category(), "Cannot finalize the staged AppImage");
    }
    if (!appimage_header(staged.path(), image.preset))
    {
        throw std::runtime_error("The download is not an AppImage for this architecture.");
    }
    confirm_original(image);
    if (stop.stop_requested())
    {
        return false;
    }
    staged.commit();
    return true;
}
}
