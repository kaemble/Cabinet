#pragma once
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

class StagedFile
{
public:
    explicit StagedFile(const std::filesystem::path& destination)
        : destination(destination), directory(make_directory(destination.parent_path())), temporary(directory / "file")
    {
    }

    ~StagedFile()
    {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        std::filesystem::remove(directory, ignored);
    }

    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;

    const std::filesystem::path& path() const
    {
        return temporary;
    }

    template<class Serialize>
    void write(Serialize serialize, std::string_view error_message) const
    {
        auto fail = [&]
        {
            throw std::runtime_error(std::string(error_message) + ": " + destination.string());
        };
        std::ofstream out(temporary);
        if (!out)
        {
            fail();
        }
        serialize(out);
        out.close();
        if (!out)
        {
            fail();
        }
    }

    void commit() const
    {
        std::filesystem::rename(temporary, destination);
    }

private:
    static std::filesystem::path make_directory(const std::filesystem::path& parent)
    {
        if (!parent.empty())
        {
            std::filesystem::create_directories(parent);
        }
        // A private sibling directory keeps staging on the destination filesystem
        // and lets each writer create its file with the usual permissions.
        auto pattern = (parent / ".cabinet-write-XXXXXX").string();
        if (!mkdtemp(pattern.data()))
        {
            const auto error = errno;
            throw std::system_error(error, std::generic_category(), "Cannot stage file in " + parent.string());
        }
        return pattern;
    }

    std::filesystem::path destination, directory, temporary;
};
