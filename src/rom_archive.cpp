#include "rom_archive.h"
#include "app_paths.h"
#include <cstdint>
#include "library.h"
#include "save_storage.h"
#include <SDL3/SDL.h>
#include <archive.h>
#include <archive_entry.h>
#include <openssl/evp.h>
#include <array>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
namespace fs = std::filesystem;
namespace rom_archive
{
namespace
{
constexpr std::int64_t limit = 512ll * 1024 * 1024;
std::string lower(std::string s)
{
    for (char& c : s)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}
bool safe(const std::string& name)
{
    if (name.empty() || name.find('\\') != std::string::npos || name.find(':') != std::string::npos ||
        fs::path(name).is_absolute())
    {
        return false;
    }
    for (const auto& part : fs::path(name))
    {
        if (part == ".." || part == ".")
        {
            return false;
        }
    }
    return true;
}
std::array<std::uintmax_t, 7> file_identity(const struct stat& status)
{
    return {status.st_dev, status.st_ino, static_cast<std::uintmax_t>(status.st_size),
            static_cast<std::uintmax_t>(status.st_mtim.tv_sec), static_cast<std::uintmax_t>(status.st_mtim.tv_nsec),
            static_cast<std::uintmax_t>(status.st_ctim.tv_sec), static_cast<std::uintmax_t>(status.st_ctim.tv_nsec)};
}
struct Reader
{
    archive* handle;
    int fd;
    std::array<std::uintmax_t, 7> opened_identity;
    explicit Reader(const fs::path& file)
    {
        fd = open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        struct stat status{};
        if (fd < 0 || fstat(fd, &status) != 0 || !S_ISREG(status.st_mode))
        {
            if (fd >= 0)
            {
                close(fd);
            }
            throw SourceUnavailable("Cannot open ZIP. Use Locate file in game details.");
        }
        opened_identity = file_identity(status);
        handle = archive_read_new();
        if (!handle)
        {
            close(fd);
            throw std::runtime_error("Cannot allocate ZIP reader");
        }
        archive_read_support_format_zip(handle);
        if (archive_read_open_fd(handle, fd, 65536) != ARCHIVE_OK)
        {
            std::string error = archive_error_string(handle) ? archive_error_string(handle) : "Cannot open ZIP";
            archive_read_free(handle);
            close(fd);
            throw std::runtime_error(error);
        }
    }
    void verify_unchanged() const
    {
        struct stat status{};
        if (fstat(fd, &status) != 0 || file_identity(status) != opened_identity)
        {
            throw std::runtime_error("ZIP changed while reading it. Try again.");
        }
    }
    ~Reader()
    {
        archive_read_free(handle);
        close(fd);
    }
};
std::string sha256(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        throw std::runtime_error("Cannot read core file");
    }
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || !EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr))
    {
        throw std::runtime_error("Cannot hash core");
    }
    std::array<char, 65536> bytes;
    while (in)
    {
        in.read(bytes.data(), bytes.size());
        if (!EVP_DigestUpdate(ctx.get(), bytes.data(), in.gcount()))
        {
            throw std::runtime_error("Cannot hash core");
        }
    }
    if (!in.eof())
    {
        throw std::runtime_error("Cannot read core file");
    }
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    if (!EVP_DigestFinal_ex(ctx.get(), hash, &length))
    {
        throw std::runtime_error("Cannot hash core");
    }
    std::ostringstream result;
    for (unsigned i = 0; i < length; ++i)
    {
        result << std::hex << std::setw(2) << std::setfill('0') << unsigned(hash[i]);
    }
    return result.str();
}
}
bool is_zip(const fs::path& path)
{
    return lower(path.extension().string()) == ".zip";
}
namespace
{
template <class UseMember>
void scan(Reader& reader, UseMember use_member)
{
    archive_entry* entry = nullptr;
    std::set<std::string> names;
    int status, count = 0;
    while ((status = archive_read_next_header(reader.handle, &entry)) == ARCHIVE_OK)
    {
        if (++count > 10000)
        {
            throw std::runtime_error("ZIP has too many entries");
        }
        const char* raw = archive_entry_pathname(entry);
        std::string name = raw ? raw : "";
        if (archive_entry_filetype(entry) != AE_IFREG || archive_entry_symlink(entry) || archive_entry_hardlink(entry))
        {
            continue;
        }
        if (!safe(name))
        {
            throw std::runtime_error("ZIP contains an unsafe filename");
        }
        if (!names.insert(name).second)
        {
            throw std::runtime_error("ZIP contains duplicate filenames");
        }
        if (identify_systems(name).empty() || lower(fs::path(name).filename().string()).starts_with("._") ||
            name.starts_with("__MACOSX/"))
        {
            continue;
        }
        if (archive_entry_is_encrypted(entry) || archive_entry_size(entry) <= 0 || archive_entry_size(entry) > limit)
        {
            throw std::runtime_error("ZIP ROM is encrypted, empty, or larger than 512 MiB");
        }
        use_member(entry, name);
    }
    if (status != ARCHIVE_EOF)
    {
        throw std::runtime_error("Cannot read ZIP directory");
    }
    reader.verify_unchanged();
}

void extract_member(Reader& reader, archive_entry* entry, const std::string& member, const fs::path& parent,
                    fs::path& dir)
{
    std::string pattern = (parent / "cabinet-rom-XXXXXX").string();
    char* directory = mkdtemp(pattern.data());
    if (!directory)
    {
        throw ExtractionWriteError("Cannot create temporary ROM directory");
    }
    dir = directory;
    std::ofstream out(dir / fs::path(member).filename(), std::ios::binary);
    if (!out)
    {
        throw ExtractionWriteError("Cannot open extracted ROM for writing");
    }
    std::array<char, 65536> buffer;
    std::int64_t total = 0;
    la_ssize_t n;
    while ((n = archive_read_data(reader.handle, buffer.data(), buffer.size())) > 0)
    {
        total += n;
        if (total > limit)
        {
            throw std::runtime_error("ZIP ROM exceeds 512 MiB");
        }
        out.write(buffer.data(), n);
        if (!out)
        {
            throw ExtractionWriteError("Cannot write extracted ROM");
        }
    }
    if (n < 0 || total != archive_entry_size(entry))
    {
        throw std::runtime_error("ZIP ROM is corrupt or incomplete");
    }
    out.close();
    if (!out)
    {
        throw ExtractionWriteError("Cannot finish extracting ROM");
    }
}
}

bool Listing::matches(const fs::path& path) const
{
    struct stat status{};
    return stat(path.c_str(), &status) == 0 && S_ISREG(status.st_mode) &&
           file_identity(status) == identity;
}

Listing list(const fs::path& path)
{
    Reader reader(path);
    Listing result;
    result.identity = reader.opened_identity;
    scan(reader, [&](archive_entry*, const std::string& name)
         {
             result.names.push_back(name);
         });
    std::sort(result.names.begin(), result.names.end());
    return result;
}

std::vector<std::string> members(const fs::path& path)
{
    return list(path).names;
}

fs::path extract(const fs::path& path, const std::string& member, const fs::path& parent)
{
    if (!safe(member))
    {
        throw std::runtime_error("Unsafe ZIP member");
    }
    Reader reader(path);
    fs::path dir;
    try
    {
        scan(reader, [&](archive_entry* entry, const std::string& name)
             {
                 if (name == member)
                 {
                     extract_member(reader, entry, member, parent, dir);
                 }
             });
        if (dir.empty())
        {
            throw std::runtime_error("Selected ROM is missing from ZIP. Reimport the archive to select another member.");
        }
        return dir;
    }
    catch (...)
    {
        if (!dir.empty())
        {
            std::error_code error;
            fs::remove_all(dir, error);
        }
        throw;
    }
}
void validate_core(const fs::path& core, const fs::path& cache, std::string_view system_id)
{
    bool bundled = false;
    for (const auto& system : systems())
    {
        if (!fs::is_regular_file(core) || !fs::is_regular_file(bundled_core(system)) ||
            !fs::equivalent(core, bundled_core(system)))
        {
            continue;
        }
        bundled = true;
        if (system.memory_content && system.id == system_id)
        {
            return;
        }
    }
    if (bundled)
    {
        throw std::runtime_error(
            "This core and system do not support ZIP imports. Extract the ROM before importing it.");
    }
    const auto record = cache / (sha256(core) + ".txt");
    const auto stored = save_storage::read(record);
    int result = 0;
    if (stored.contains("memory"))
    {
        result = stored.at("memory") == "1" ? 10 : 11;
    }
    else
    {
        const auto program = sibling_runner().string(), file = fs::absolute(core).string();
        const char* args[]{program.c_str(), "--internal-core-info", file.c_str(), nullptr};
        auto* process = SDL_CreateProcess(args, false);
        if (!process)
        {
            throw std::runtime_error("Cannot inspect custom core");
        }
        const auto deadline = SDL_GetTicks() + 5000;
        while (!SDL_WaitProcess(process, false, &result) && SDL_GetTicks() < deadline)
        {
            SDL_Delay(5);
        }
        if (SDL_GetTicks() >= deadline)
        {
            SDL_KillProcess(process, true);
            SDL_WaitProcess(process, true, &result);
            result = 0;
        }
        SDL_DestroyProcess(process);
        if (result != 10 && result != 11)
        {
            throw std::runtime_error("Custom core inspection failed");
        }
        save_storage::write(record, {{"memory", (result == 10) ? "1" : "0"}});
    }
    if (result != 10)
    {
        // need_fullpath describes how content is supplied, not whether a ZIP
        // can be used. Home already extracts the selected ROM to a real file.
        // Keep this limited to single-file cartridges: disc descriptors can
        // reference tracks that are not part of the selected ZIP member.
        for (const auto& system : systems())
        {
            if (system.id == system_id && system.memory_content)
            {
                return;
            }
        }
        throw std::runtime_error(
            "This core requires unpacked content for this system. Extract the ZIP and use Locate file in Details.");
    }
}
}
