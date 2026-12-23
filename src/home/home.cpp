#include "home_window.h"
#include "app_paths.h"
#include "save_storage.h"
#include <charconv>
#include <limits>

static constexpr float grid_title_width_scale = 0.9f;

static void trim_rom_cache(HomeLogger logger)
{
    const char* home = SDL_getenv("HOME");
    if (!home || !*home)
    {
        return;
    }
    constexpr std::uintmax_t bytes_per_mib = 1024 * 1024;
    constexpr std::uintmax_t default_limit_mib = 1024;
    std::uintmax_t limit_mib = default_limit_mib;
    const auto settings = save_storage::read(application_config() / "home.conf");
    if (const auto setting = settings.find("rom_cache_limit_mib"); setting != settings.end())
    {
        const auto& value = setting->second;
        const auto end = value.data() + value.size();
        const auto result = std::from_chars(value.data(), end, limit_mib);
        if (result.ec != std::errc{} || result.ptr != end || limit_mib == 0 ||
            limit_mib > std::numeric_limits<std::uintmax_t>::max() / bytes_per_mib)
        {
            logger.write(HomeLogLevel::Warn, "Invalid rom_cache_limit_mib in home.conf. Using 1024 MiB.");
            limit_mib = default_limit_mib;
        }
    }
    rom_cache::trim(limit_mib * bytes_per_mib);
}

Home::Home(SDL_Window* window, SDL_Renderer* renderer, const fs::path& data, std::string executable,
           HomeLogger logger, SteamGridDB::Request artwork_request)
    : window(window), renderer(renderer), text(renderer), grid_titles(renderer, grid_title_width_scale),
      boxart(renderer, data), library(data / "library.sqlite3"), process(logger), logger(logger), executable(std::move(executable)),
      data_dir(data.string()), browser(data, logger)
{
    this->artwork_request = std::move(artwork_request);
    trim_rom_cache(logger);
    const auto credentials = save_storage::read(data / "steamgriddb" / "key.conf");
    if (credentials.contains("api_key"))
    {
        api_key = credentials.at("api_key");
    }
    const auto settings = save_storage::read(fs::path(data_dir) / "home.conf");
    swap_confirm_cancel = settings.contains("swap_confirm_cancel") && settings.at("swap_confirm_cancel") == "1";
    dual_screen = settings.contains("dual_screen") && settings.at("dual_screen") == "1";
    all = library.games();
    recount_systems();
    refilter();
    if (!discover())
    {
        logger.write(HomeLogLevel::Info, "Controller not detected");
    }
    logger.write(HomeLogLevel::Debug, "Library data: " + data_dir);
    logger.write(HomeLogLevel::Debug, "Runner executable: " + this->executable);
    logger.write(HomeLogLevel::Debug, "Loaded " + std::to_string(all.size()) + " library entries");
}

Home::~Home()
{
    update_stop.request_stop();
    if (pad)
    {
        SDL_CloseGamepad(pad);
    }
}

void Home::set_renderer(SDL_Renderer* value)
{
    text.set_renderer(value);
    grid_titles.set_renderer(value);
    boxart.set_renderer(value);
    renderer = value;
    measured_playtime_width = 0;
    hits.clear();
    needs_redraw = true;
}

bool Home::focused() const
{
    const auto flags = SDL_GetWindowFlags(window);
    return (flags & SDL_WINDOW_INPUT_FOCUS) && !(flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN));
}

bool Home::can_release_renderer() const
{
    return process.active() && process.ready() && !focused();
}

void Home::recount_systems()
{
    system_counts.clear();
    for (const auto& entry : all)
    {
        ++system_counts[entry.system];
    }
}

void Home::cache_game(const Game& changed)
{
    const auto existing = std::find_if(all.begin(), all.end(),
                                       [&](const Game& entry)
                                       {
                                           return entry.id == changed.id;
                                       });
    if (existing != all.end())
    {
        if (existing->title == changed.title)
        {
            const bool system_changed = existing->system != changed.system;
            *existing = changed;
            if (system_changed)
            {
                recount_systems();
            }
            return;
        }
        all.erase(existing);
    }
    all.insert(std::lower_bound(all.begin(), all.end(), changed, game_title_less), changed);
    recount_systems();
}
void Home::refresh(std::int64_t id)
{
    if (const auto changed = library.game(id))
    {
        cache_game(*changed);
    }
    else
    {
        std::erase_if(all,
                      [&](const Game& entry)
                      {
                          return entry.id == id;
                      });
        recount_systems();
    }
    refilter(id);
}
void Home::refilter(std::int64_t preserve)
{
    needs_redraw = true;
    sidebar = std::clamp(sidebar, 0, system_count() + 2);
    if (toolbar == 0 && !can_add_game())
    {
        toolbar = 1;
    }
    if (!preserve && game())
    {
        preserve = game()->id;
    }
    auto filter = (sidebar == 1)   ? LibraryFilter::Favorites
                  : (sidebar == 2) ? LibraryFilter::Recent
                                   : LibraryFilter::All;
    measured_playtime_width = 0;
    visible = filter_games(all, (sidebar >= 3) ? systems()[sidebar - 3].id : "", filter, query);
    selected = 0;
    for (std::size_t i = 0; i < visible.size(); ++i)
    {
        if (visible[i].id == preserve)
        {
            selected = static_cast<int>(i);
        }
    }
    first_row = 0;
}

int Home::wait_timeout() const
{
    const bool has_focus = focused();
    if (needs_redraw && has_focus && renderer)
    {
        return 0;
    }
    int timeout = -1;
    auto sooner = [&](int delay)
    {
        if (timeout < 0 || delay < timeout)
        {
            timeout = delay;
        }
    };
    if (browser.loading() || artwork_task.valid() || !queued_artwork.empty() || archive_task.valid() ||
        update_check.valid() || update_download.valid())
    {
        sooner(50);
    }
    if (process.active())
    {
        sooner(has_focus ? 100 : 500);
    }
    if (!renderer)
    {
        sooner(500);
    }
    const auto now = SDL_GetTicks();
    if (has_focus && text_field != TextField::None)
    {
        sooner(next_caret > now ? static_cast<int>(next_caret - now) : 0);
    }
    if (has_focus && repeat_direction)
    {
        sooner((repeat_at > now) ? static_cast<int>(repeat_at - now) : 0);
    }
    if (message_until > now)
    {
        sooner(static_cast<int>(message_until - now));
    }
    return timeout;
}

void Home::tick()
{
    poll_update();
    if (!running)
    {
        return;
    }
    poll_artwork();
    poll_archive();
    if (text_field != TextField::None && focused() && SDL_GetTicks() >= next_caret)
    {
        caret_visible = !caret_visible;
        next_caret = SDL_GetTicks() + 500;
        needs_redraw = true;
    }
    if (message_until && SDL_GetTicks() >= message_until)
    {
        message_until = 0;
        needs_redraw = true;
    }
    if (const auto error = browser.poll())
    {
        needs_redraw = true;
        if (!error->empty())
        {
            notify(*error);
            logger.write(HomeLogLevel::Warn, *error);
        }
        if (browser.purpose() == BrowsePurpose::Archive && modal == Modal::Browse &&
            browser.items().size() == 1 && error->empty())
        {
            choose_file(browser.items()[0].path);
        }
    }
    if (process.active())
    {
        auto exit = process.poll();
        bool changed = false;
        if (process.ready() && !played_recorded)
        {
            library.played(launched_id);
            if (launched_with_controller)
            {
                library.record_session();
            }
            played_recorded = true;
            changed = true;
        }
        if (exit)
        {
            library.sync_playtime(launched_id);
            changed = true;
        }
        if (changed)
        {
            refresh(launched_id);
        }
        if (exit)
        {
            if (modal == Modal::Stop)
            {
                back();
            }
            notify(process.stopping() ? "Game stopped."
                   : (*exit == 0) ? "Game closed. Welcome back." : process.error(*exit));
            if (process.missing_source() && modal == Modal::Details && game() && game()->id == launched_id)
            {
                start_browse(BrowsePurpose::Locate);
            }
            SDL_RaiseWindow(window);
        }
    }
    controller_input(focused());
}
