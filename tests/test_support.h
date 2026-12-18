#pragma once
#include <filesystem>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>

inline std::vector<char> read_content(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        throw std::runtime_error("Cannot open file: " + path.string());
    }
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

class TestDirectory {
public:
    std::filesystem::path path;
    explicit TestDirectory(const std::string& name, const std::filesystem::path& base = std::filesystem::temp_directory_path()) {
        std::filesystem::create_directories(base);
        auto pattern = (base / (name + "-XXXXXX")).string();
        const auto* result = mkdtemp(pattern.data());
        if (!result) throw std::runtime_error("Cannot create test directory");
        path = result;
    }
    ~TestDirectory() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    TestDirectory(const TestDirectory&) = delete;
    TestDirectory& operator=(const TestDirectory&) = delete;
};
