#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
namespace rom_archive
{
struct SourceUnavailable : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

struct ExtractionWriteError : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

bool is_zip(const std::filesystem::path& path);
class Listing
{
public:
    const std::vector<std::string>& members() const
    {
        return names;
    }
    bool matches(const std::filesystem::path& path) const;

private:
    friend Listing list(const std::filesystem::path& path);
    friend std::vector<std::string> members(const std::filesystem::path& path);
    std::array<std::uintmax_t, 7> identity{};
    std::vector<std::string> names;
};

Listing list(const std::filesystem::path& path);
std::vector<std::string> members(const std::filesystem::path& path);
// Returns a private directory containing only the selected ROM.
std::filesystem::path extract(const std::filesystem::path& path, const std::string& member,
                              const std::filesystem::path& parent = std::filesystem::temp_directory_path());
// The caller verifies that the selected member's extension matches the system.
void validate_core(const std::filesystem::path& core, const std::filesystem::path& cache, std::string_view system_id);
}
