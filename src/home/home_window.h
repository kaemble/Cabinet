#pragma once
#include "appimage_update.h"
#include "file_browser.h"
#include "text_edit.h"
#include "boxart.h"
#include "disc_playlist.h"
#include "steamgriddb.h"
#include <cstdint>
#include <cstddef>
#include "library.h"
#include "game_process.h"
#include "ui_text.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <utility>

namespace fs = std::filesystem;

class Home
{
    enum class Modal
    {
        None,
        Menu,
        Settings,
        ApiKey,
        SteamGrid,
        Details,
        MultiDisc,
        Edit,
        Browse,
        CheckArchive,
        Update,
        Bios,
        Remove,
        Stop,
        Discard
    };
    struct Hit
    {
        SDL_FRect rect;
        int kind, index;
    };
    enum class TextField
    {
        None, Search, Title, RunnerFlags, ApiKey, Artwork
    };
    static constexpr SDL_Color ink{255, 255, 255, 255}, muted{187, 187, 187, 255};

public:
    static constexpr SDL_Color accent{123, 147, 203, 255};
    Home(SDL_Window* window, SDL_Renderer* renderer, const fs::path& data, std::string executable,
         HomeLogger logger = {}, SteamGridDB::Request artwork_request = {});
    ~Home();
    void set_renderer(SDL_Renderer* value);
    bool focused() const;
    bool can_release_renderer() const;
    void event(SDL_Event event);
    void tick();
    int wait_timeout() const;
    bool needs_redraw = true;
    void controller_input(bool focused);
    void draw();
    struct Layout
    {
        static constexpr float compact_row_gap = 4;
        float width = 1200, height = 800, side = 248, left = 280, content = 888;
        float gap = 18, bar_height = 44, header_height = 60, toolbar_height = 44, grid_top = 140;
        float card_width = 224, card_height = 224, row_height = 49, system_height = 32, systems_top = 220;
        int body = 18, small = 16, heading = 32;
        int columns = 3, grid_rows = 2, list_rows = 8;
        float grid_art_size() const
        {
            return card_width - gap * 2;
        }
        void resize(int window_width, int window_height);
    } layout;
    void update_layout();
    void import_file(const fs::path& path, bool custom = false);
    void select_system(const std::string& id);
    void report_error(const std::string& error)
    {
        notify(error);
        logger.write(HomeLogLevel::Error, error);
    }
    void check_for_appimage_update();
    bool restart_for_update = false;
    bool running = true;

private:
    SDL_Window* window;
    SDL_Renderer* renderer;
    TextRenderer text;
    TextRenderer grid_titles;
    BoxArt boxart;
    Library library;
    GameProcess process;
    HomeLogger logger;
    std::string executable, data_dir, message, query;
    std::uint64_t message_until = 0;
    std::optional<appimage_update::Image> update_image;
    std::optional<appimage_update::Release> update_release;
    std::stop_source update_stop;
    std::future<std::optional<appimage_update::Release>> update_check;
    std::future<bool> update_download;
    void poll_update();
    void download_update();
    void cancel_update();
    std::vector<Game> all, visible;
    std::vector<Hit> hits;
    int sidebar = 0, selected = 0, focus = 0, toolbar = 0, first_row = 0;
    bool list_view = false;
    TextField text_field = TextField::None;
    bool swap_confirm_cancel = false, dual_screen = false;
    std::string api_key, key_draft, artwork_query, queued_artwork, artwork_title;
    SteamGridDB::Request artwork_request;
    struct ArtworkResult
    {
        std::vector<SteamGridGame> games;
        std::string image, error;
        std::uint64_t generation = 0;
        bool searching = false;
    };
    std::future<ArtworkResult> artwork_task;
    std::vector<SteamGridGame> artwork_games;
    std::uint64_t artwork_generation = 0, artwork_task_generation = 0;
    bool artwork_loading() const
    {
        return (artwork_task.valid() && artwork_task_generation == artwork_generation) || !queued_artwork.empty();
    }
    void fetch_artwork(std::int64_t game_id = 0, bool automatic = false);
    void import_artwork();
    void poll_artwork();
    std::string& input_value()
    {
        switch (text_field)
        {
        case TextField::Title: return draft.title;
        case TextField::RunnerFlags: return draft.runner_flags;
        case TextField::ApiKey: return key_draft;
        case TextField::Artwork: return artwork_query;
        default: return query;
        }
    }
    TextEdit text_edit;
    float text_scroll = 0;
    SDL_FRect text_rect{};
    bool text_dragging = false, caret_visible = true;
    std::uint64_t next_caret = 0;
    Modal modal = Modal::None;
    int choice = 0;
    Game draft;
    std::vector<fs::path> discs;
    std::optional<int> disc_move_origin;
    bool disc_order_changed = false;
    bool bios_for_import = false, bios_installed = false;
    std::string bios_system;
    bool editing = false, dirty = false, exit_after_discard = false;
    bool locate_from_editor = false;
    FileBrowser browser;
    std::shared_ptr<const rom_archive::Listing> draft_archive;
    using ArchiveCommit = std::function<void(const Library::ArchiveValidation*)>;
    std::future<Library::ArchiveValidation> archive_task;
    ArchiveCommit archive_commit;
    Modal archive_return = Modal::None;
    float sidebar_scroll = 0;
    int sidebar_tracked = -1;
    float sidebar_view_height = 0;
    SDL_Gamepad* pad = nullptr;
    std::array<bool, 9> previous{};
    bool controller_blocked = true;
    std::uint64_t repeat_at = 0;
    int repeat_direction = 0;
    std::int64_t launched_id = 0;
    bool launched_with_controller = false;
    bool played_recorded = false;
    std::map<std::string, int> system_counts;
    void recount_systems();
    float measured_playtime_width = 0;
    void cache_game(const Game& changed);
    void refresh(std::int64_t id);
    void refilter(std::int64_t preserve = 0);
    void notify(std::string value)
    {
        needs_redraw = true;
        message = std::move(value);
        message_until = SDL_GetTicks() + 7000;
    }
    bool discover();
    void block_controller()
    {
        controller_blocked = true;
        previous.fill(true);
        repeat_direction = 0;
        repeat_at = 0;
    }
    void navigate(int dx, int dy);
    void activate(bool with_controller = false);
    void back();
    void open_menu();
    void request_close();
    int system_count() const
    {
        return static_cast<int>(systems().size()) - (system_counts.contains("generic") ? 0 : 1);
    }
    bool can_add_game() const
    {
        return sidebar >= 3 && systems()[sidebar - 3].id != "generic";
    }
    void start_browse(BrowsePurpose intent);
    void choose_file(const fs::path& path);
    void browse_archive(const fs::path& path, BrowsePurpose intent);
    void finish_locate(const fs::path& path, const fs::path& member = {});
    void check_archive(const Game& game, const Game* previous,
                       std::shared_ptr<const rom_archive::Listing> listing, ArchiveCommit commit);
    void poll_archive();
    void edit_game();
    void open_discs();
    void add_disc(const fs::path& path);
    void stage_discs();
    bool disc_selected() const;
    void remove_disc();
    void toggle_disc_move();
    void move_disc(int destination);
    void finish_import();
    void save_import(const Library::ArchiveValidation* archive);
    void set_system(int direction);
    void stop_text();
    void start_text(TextField field);
    TextField input_field(int kind, int index) const;
    const char* input_prefix() const;
    void text_changed();
    void reset_caret();
    void place_caret(const SDL_FRect& rect, float x, bool extend);
    void draw_text_input(const SDL_FRect& rect);
    bool can_clear_search() const
    {
        return modal == Modal::None && !query.empty() && (text_field == TextField::Search || (focus == 2 && toolbar == 1));
    }
    void clear_search()
    {
        if (can_clear_search())
        {
            query.clear();
            text_edit.begin(query);
            reset_caret();
            refilter();
        }
    }
    void close_editor();
    Game* game()
    {
        return visible.empty() ? nullptr : &visible[static_cast<std::size_t>(selected)];
    }
    static bool game_file_missing(const Game& game)
    {
        std::error_code error;
        return (game.disc_order.empty() || !disc_playlist::supports(game.system)) &&
               !game.path.empty() && rom_cache::find(game).empty() && !fs::is_regular_file(game.path, error);
    }
    enum class EditAction
    {
        Title, System, Core, Favorite, BoxArt, Content, Artwork, RunnerFlags, Locate, MultiDisc, Save, Cancel
    };
    struct EditRow
    {
        EditAction action;
        std::string label;
    };
    std::vector<EditRow> edit_rows() const;
    int edit_index(EditAction action) const;
    std::vector<std::string> modal_rows();
    std::string footer_description();
    void box(SDL_FRect rect, SDL_Color color);
    void label(float x, float y, const std::string& value, int size = 16, SDL_Color color = ink, float max = 10000)
    {
        text.draw(x, y, value, size, color, max);
    }
    void button(SDL_FRect rect, const std::string& title, bool active, int kind, int index,
                const std::string& icon = {}, int text_size = 0);
    void draw_modal();
};
