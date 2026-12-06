#include "game_process.h"
#include "disc_playlist.h"
#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include "rom_archive.h"
#include <chrono>
#include <string_view>

std::vector<std::string> parse_runner_flags(std::string_view flags)
{
    constexpr std::string_view whitespace = " \t\n\r\f\v";
    std::vector<std::string> args;
    std::size_t next = 0;
    while ((next = flags.find_first_not_of(whitespace, next)) != std::string_view::npos)
    {
        std::string arg;
        char quote = 0;
        while (next < flags.size())
        {
            const char c = flags[next++];
            if (!quote && whitespace.find(c) != std::string_view::npos)
            {
                break;
            }
            if (c == '\\' && quote != '\'')
            {
                if (next == flags.size())
                {
                    throw std::runtime_error("Extra runner flags end with an incomplete escape.");
                }
                if (!quote || flags[next] == '"' || flags[next] == '\\')
                {
                    arg += flags[next++];
                    continue;
                }
            }
            if (c == quote && quote)
            {
                quote = 0;
            }
            else if (!quote && (c == '"' || c == '\''))
            {
                quote = c;
            }
            else
            {
                arg += c;
            }
        }
        if (quote)
        {
            throw std::runtime_error("Extra runner flags contain an unclosed quote.");
        }
        args.push_back(std::move(arg));
    }
    return args;
}

void GameProcess::source_changed(const Game& before, const Game& after)
{
    if (before.archive_member.empty() || (before.path == after.path && before.archive_member == after.archive_member))
    {
        return;
    }
    if (active() && pending_game.id == before.id)
    {
        discard_cached_rom = true;
        return;
    }
    rom_cache::invalidate(before);
}

void GameProcess::cleanup()
{
    if (discard_cached_rom)
    {
        rom_cache::invalidate(pending_game);
        discard_cached_rom = false;
    }
    pending_game = {};
    if (!temporary_content.empty())
    {
        std::error_code error;
        std::filesystem::remove_all(temporary_content, error);
        temporary_content.clear();
    }
}
GameProcess::~GameProcess()
{
    if (preparation.valid())
    {
        try
        {
            temporary_content = preparation.get().temporary_directory;
        }
        catch (...)
        {
        }
    }
    if (process)
    {
        // Home normally refuses to close while a game runs. Preserve its ROM
        // if exceptional teardown occurs before the child exits.
        int code = 0;
        const bool exited = SDL_WaitProcess(process, false, &code);
        SDL_DestroyProcess(process);
        if (!exited)
        {
            return;
        }
    }
    cleanup();
}
void GameProcess::start(const std::string& executable, const Game& game, const std::vector<std::string>& extra,
                        const std::vector<std::filesystem::path>& added_discs)
{
    if (active())
    {
        throw std::runtime_error("A game is already running. Close its window before launching another.");
    }
    stop_deadline.reset();
    source_unavailable = false;
    auto arguments = extra;
    const auto flags = parse_runner_flags(game.runner_flags);
    arguments.insert(arguments.end(), flags.begin(), flags.end());
    const bool supports_discs = disc_playlist::supports(game.system);
    const bool edited_discs = supports_discs && !game.disc_order.empty();
    if (rom_cache::uses_extraction(game))
    {
        if (game.archive_member.empty())
        {
            throw std::runtime_error("No ROM selected inside ZIP");
        }
        pending_executable = executable;
        pending_game = game;
        pending_extra = std::move(arguments);
        log.clear();
        started = false;
        logger.write(HomeLogLevel::Info, "Preparing game from ZIP: " + game.path + " / " + game.archive_member);
        preparation = std::async(std::launch::async, [game]
                                 {
                                     return rom_cache::prepare(game);
                                 });
        return;
    }
    auto content = game;
    const bool playlist = disc_playlist::is_playlist(game.path);
    if (supports_discs && (edited_discs || playlist || !added_discs.empty()))
    {
        if (!edited_discs && !playlist && !disc_playlist::is_image(game.path, game.system))
        {
            throw std::runtime_error("Link a compatible first disc before playing this set.");
        }
        const auto discs = edited_discs ? game.disc_order : disc_playlist::files(game.path, added_discs);
        for (const auto& disc : discs)
        {
            if (!std::filesystem::is_regular_file(disc))
            {
                throw std::runtime_error("Disc file is missing: " + disc.string());
            }
        }
        if (discs.size() > 1 && std::ranges::find(arguments, "--multi-disc") == arguments.end())
        {
            arguments.push_back("--multi-disc");
        }
        if (edited_discs ? (discs.size() != 1 || discs.front() != game.path) : !added_discs.empty())
        {
            const auto prepared = disc_playlist::prepare(game.path, discs);
            temporary_content = prepared.parent_path();
            content.path = prepared.string();
        }
    }
    try
    {
        launch(executable, content, arguments);
    }
    catch (...)
    {
        cleanup();
        throw;
    }
}
void GameProcess::launch(const std::string& executable, const Game& game, const std::vector<std::string>& extra)
{
    if (!std::filesystem::is_regular_file(executable))
    {
        throw std::runtime_error("cabinet-runner is missing. Put it beside cabinet or use --runner PATH.");
    }
    if (!game.path.empty() && !std::filesystem::is_regular_file(game.path))
    {
        throw std::runtime_error("Game file is missing. Use Locate file in game details.");
    }
    if (game.core.empty() || !std::filesystem::is_regular_file(game.core))
    {
        throw std::runtime_error("Core file is missing. Choose a core in Details.");
    }
    std::vector<std::string> args{executable, "--core", game.core, "--system", game.system};
    if (!game.path.empty())
    {
        args.push_back("--rom");
        args.push_back(game.path);
    }
    if (!game.save_id.empty())
    {
        args.push_back("--game-id");
        args.push_back(game.save_id);
    }
    if (!game.save_name.empty())
    {
        args.push_back("--save-name");
        args.push_back(game.save_name);
    }
    args.push_back("--playtime");
    args.push_back(std::to_string(game.playtime));
    args.insert(args.end(), extra.begin(), extra.end());
    const auto append_env_flag = [&args](const char* variable, const char* flag)
    {
        if (const char* value = SDL_getenv(variable); value && std::string_view(value) == "1")
        {
            args.push_back(flag);
        }
    };
    append_env_flag("CABINET_DUAL_SCREEN", "--dual-screen");
    append_env_flag("CABINET_ALLOW_FILESYSTEM", "--allow-filesystem");
    append_env_flag("CABINET_ALLOW_NETWORK", "--allow-network");
    std::vector<const char*> pointers;
    for (const auto& arg : args)
    {
        pointers.push_back(arg.c_str());
    }
    pointers.push_back(nullptr);
    auto* environment = SDL_CreateEnvironment(true);
    if (!environment || !SDL_SetEnvironmentVariable(environment, "CABINET_HOME_CONTROL", "1", true))
    {
        const std::string error = SDL_GetError();
        SDL_DestroyEnvironment(environment);
        throw std::runtime_error(error);
    }
    auto props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, pointers.data());
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, environment);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
    logger.write(HomeLogLevel::Info, "Launching cabinet-runner: " + shell_command(args));
    process = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    SDL_DestroyEnvironment(environment);
    if (!process)
    {
        throw std::runtime_error(SDL_GetError());
    }
    log.clear();
    started = false;
}
void GameProcess::stop()
{
    if (!active() || stopping())
    {
        return;
    }
    if (process)
    {
        auto* input = SDL_GetProcessInput(process);
        if (!input || SDL_WriteIO(input, "q", 1) != 1)
        {
            logger.write(HomeLogLevel::Warn, "Could not send stop to cabinet-runner: " + std::string(SDL_GetError()));
        }
    }
    stop_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
}
std::optional<int> GameProcess::poll()
{
    if (preparation.valid())
    {
        if (preparation.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
        {
            return {};
        }
        try
        {
            auto prepared = preparation.get();
            temporary_content = std::move(prepared.temporary_directory);
            if (stopping())
            {
                cleanup();
                return 0;
            }
            auto game = pending_game;
            game.path = prepared.path.string();
            launch(pending_executable, game, pending_extra);
        }
        catch (const std::exception& error)
        {
            cleanup();
            if (stopping())
            {
                return 0;
            }
            source_unavailable = dynamic_cast<const rom_archive::SourceUnavailable*>(&error) != nullptr;
            log = std::string("Cabinet: ") + error.what() + "\n";
            logger.write(HomeLogLevel::Error, error.what());
            return 1;
        }
    }
    if (!process)
    {
        return {};
    }
    auto drain = [&]
    {
        char buffer[4096];
        auto stream = SDL_GetProcessOutput(process);
        // Bound work per UI tick while continuously draining the child's pipe.
        for (int i = 0; stream && i < 32; ++i)
        {
            std::size_t n = SDL_ReadIO(stream, buffer, sizeof(buffer));
            if (!n)
            {
                break;
            }
            log.append(buffer, n);
            if (!started && (log.find("\nLoaded ") != std::string::npos || log.starts_with("Loaded ")))
            {
                started = true;
                logger.write(HomeLogLevel::Debug, "cabinet-runner reported the game ready");
            }
            if (log.size() > 32768)
            {
                log.erase(0, log.size() - 32768);
            }
        }
    };
    drain();
    int code = 0;
    if (!SDL_WaitProcess(process, false, &code))
    {
        if (stop_deadline && std::chrono::steady_clock::now() >= *stop_deadline)
        {
            if (!SDL_KillProcess(process, true))
            {
                stop_deadline.reset();
                throw std::runtime_error(std::string("Could not stop the game: ") + SDL_GetError());
            }
            stop_deadline = std::chrono::steady_clock::time_point::max();
        }
        return {};
    }
    drain();
    SDL_DestroyProcess(process);
    process = nullptr;
    cleanup();
    logger.write(HomeLogLevel::Info, "cabinet-runner exited with status " + std::to_string(code));
    if (stopping())
    {
        return code;
    }
    if (code != 0)
    {
        logger.write(HomeLogLevel::Error, error(code));
    }
    else if (!started)
    {
        logger.write(HomeLogLevel::Warn, "cabinet-runner exited before reporting a loaded game");
    }
    return code;
}
std::string GameProcess::error(int code) const
{
    auto pos = log.rfind("Cabinet: ");
    if (pos != std::string::npos)
    {
        return log.substr(pos + 9, log.find('\n', pos) - pos - 9);
    }
    return (code < 0) ? "The game process crashed. Your library is still available."
                      : "The game could not start. Check its core and required firmware.";
}
