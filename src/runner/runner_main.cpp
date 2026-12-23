#include "runner_options.h"
#include "runner_network.h"
#include "runner_filesystem.h"
#include "app_paths.h"
#include "build_version.h"
#include <SDL3/SDL.h>
#include <libretro.h>
#include <atomic>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <exception>
#include <stdexcept>
#include <string_view>

static std::atomic<bool> termination_requested{false};
static_assert(decltype(termination_requested)::is_always_lock_free);

static void request_termination(int)
{
    termination_requested.store(true, std::memory_order_relaxed);
}

static int probe_core(const char* path)
{
    auto* library = SDL_LoadObject(path);
    if (!library)
    {
        return 2;
    }
    const auto get_info =
        reinterpret_cast<decltype(&retro_get_system_info)>(SDL_LoadFunction(library, "retro_get_system_info"));
    if (!get_info)
    {
        SDL_UnloadObject(library);
        return 2;
    }
    retro_system_info info{};
    get_info(&info);
    const int result = info.need_fullpath ? 11 : 10;
    SDL_UnloadObject(library);
    return result;
}

int main(int argc, char** argv)
{
    int result = 0;
    try
    {
        if (argc > 1 && std::string_view(argv[1]) == "--internal-core-info")
        {
            if (argc != 3 || !*argv[2])
            {
                throw std::runtime_error("Usage: cabinet-runner --internal-core-info PATH");
            }
            restrict_runner_network();
            const char* allow_filesystem = SDL_getenv("CABINET_ALLOW_FILESYSTEM");
            if (!allow_filesystem || std::string_view(allow_filesystem) != "1")
            {
                restrict_runner_filesystem({});
            }
            return probe_core(std::filesystem::absolute(argv[2]).string().c_str());
        }
        if (std::signal(SIGTERM, request_termination) == SIG_ERR)
        {
            throw std::runtime_error("Could not install SIGTERM handler");
        }
        auto options = parse_runner_options(argc, argv);
        if (options.help)
        {
            print_runner_help(std::cout);
            return 0;
        }
        if (options.version)
        {
            std::cout << cabinet_build::version << '\n';
            return 0;
        }
        if (options.skip_exit_confirmation && std::signal(SIGINT, request_termination) == SIG_ERR)
        {
            throw std::runtime_error("Could not install SIGINT handler");
        }
        if (!options.allow_network)
        {
            restrict_runner_network();
        }
#ifdef __linux__
        if (!options.allow_filesystem)
        {
            const std::filesystem::path devices = "/dev";
            const auto data = application_data(options.data_dir);
            const auto config = application_config(options.data_dir);
            if (config == data / "config")
            {
                restrict_runner_filesystem({data, devices});
            }
            else
            {
                restrict_runner_filesystem({data, config, devices});
            }
        }
#endif
        result = run_game(options, termination_requested);
    }
    catch (const std::exception& error)
    {
        std::cerr << "Cabinet: " << error.what() << '\n';
        result = 1;
    }
    SDL_Quit();
    return result;
}
