#pragma once
#include <SDL3/SDL.h>
#include "library.h"
#include "home_log.h"
#include "rom_cache.h"
#include <chrono>
#include <optional>
#include <future>
#include <string_view>

std::vector<std::string> parse_runner_flags(std::string_view flags);

// One active game per home window. The child owns its SDL window and core.
class GameProcess
{
public:
    ~GameProcess();
    explicit GameProcess(HomeLogger logger = {}) : logger(logger)
    {
    }
    GameProcess(const GameProcess&) = delete;
    GameProcess& operator=(const GameProcess&) = delete;
    void start(const std::string& executable, const Game& game, const std::vector<std::string>& extra = {},
               const std::vector<std::filesystem::path>& added_discs = {});
    void source_changed(const Game& before, const Game& after);
    void stop();
    std::optional<int> poll();
    bool active() const
    {
        return process != nullptr || preparation.valid();
    }
    bool ready() const
    {
        return started;
    }
    bool missing_source() const
    {
        return source_unavailable;
    }
    bool stopping() const
    {
        return stop_deadline.has_value();
    }
    const std::string& output() const
    {
        return log;
    }
    std::string error(int code) const;

private:
    void launch(const std::string& executable, const Game& game, const std::vector<std::string>& extra);
    void cleanup();
    std::future<rom_cache::PreparedRom> preparation;
    std::filesystem::path temporary_content;
    Game pending_game;
    std::string pending_executable;
    std::vector<std::string> pending_extra;
    HomeLogger logger;
    SDL_Process* process = nullptr;
    bool started = false;
    bool source_unavailable = false;
    bool discard_cached_rom = false;
    std::optional<std::chrono::steady_clock::time_point> stop_deadline;
    std::string log;
};
