#include "runner_filesystem.h"
#include "test_support.h"
#include <cerrno>
#include <fstream>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

static void check_rules(const std::filesystem::path& base)
{
    const auto data = base / "data";
    const auto config = base / "config";
    const auto rom = base / "rom";
    restrict_runner_filesystem({data, config});
    std::string contents;
    std::ifstream(rom) >> contents;
    std::filesystem::create_symlink(rom, data / "link");
    if (contents != "fixture" || std::ofstream(rom, std::ios::app) || std::ofstream(base / "outside") ||
        truncate((data / "link").c_str(), 0) != -1 || errno != EACCES || unlink(rom.c_str()) != -1 || errno != EACCES)
    {
        throw std::runtime_error("Unexpected access outside the writable directories");
    }
    for (const auto& root : {data, config})
    {
        std::filesystem::create_directory(root / "sub");
        std::ofstream(root / "temp") << "save";
        std::filesystem::rename(root / "temp", root / "sub/save");
        std::filesystem::resize_file(root / "sub/save", 1);
        std::filesystem::remove(root / "sub/save");
    }
}

int main()
{
    TestDirectory directory("cabinet-landlock");
    std::ofstream(directory.path / "rom") << "fixture";
    const auto child = fork();
    if (child == 0)
    {
        try
        {
            check_rules(directory.path);
            _exit(0);
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
            _exit(1);
        }
    }
    int status = 0;
    return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
