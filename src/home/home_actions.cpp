#include "home_window.h"
#include "firmware.h"
#include "save_storage.h"

std::vector<Home::EditRow> Home::edit_rows() const
{
    const int sys = system_index(draft.system);
    const std::string system = draft.system == "generic" ? "Generic" : sys < 0 ? "Choose a system" : systems()[sys].name;
    const std::string core = draft.core.empty() ? "Choose a core file" : fs::path(draft.core).filename().string();
    std::vector<EditRow> rows{
        {EditAction::Title, "Title: " + draft.title},
        {EditAction::System, "System: " + system},
        {EditAction::Core, "Core: " + core}
    };
    if (!editing)
    {
        rows.push_back({EditAction::Favorite, draft.favorite ? "Favorite: yes" : "Favorite: no"});
    }
    if (editing)
    {
        rows.push_back({EditAction::BoxArt, boxart.pending() ? "Box art: new image selected" : "Box art: choose image"});
    }
    else if (draft.system == "generic")
    {
        const std::string rom = draft.path.empty() ? "Skip (run without content)" : fs::path(draft.path).filename().string();
        rows.push_back({EditAction::Content, "ROM: " + rom});
    }
    if (!api_key.empty())
    {
        rows.push_back({EditAction::Artwork, artwork_loading() ? "SteamGridDB: loading... (select to cancel)"
                   : boxart.pending() ? "SteamGridDB: image selected (search again)" : "SteamGridDB: find box art"});
    }
    if (editing)
    {
        rows.push_back({EditAction::RunnerFlags, draft.runner_flags.empty() ? "Extra runner flags"
                                                                            : "Extra runner flags: " + draft.runner_flags});
        rows.push_back({EditAction::Locate, "Locate file"});
        if (disc_playlist::supports(draft.system))
        {
            rows.push_back({EditAction::MultiDisc, "Multi-disc"});
        }
    }
    rows.push_back({EditAction::Save, editing ? "Save changes" : "Add to library"});
    rows.push_back({EditAction::Cancel, "Cancel"});
    return rows;
}

int Home::edit_index(EditAction action) const
{
    const auto rows = edit_rows();
    const auto row = std::ranges::find(rows, action, &EditRow::action);
    return static_cast<int>(row - rows.begin());
}

std::vector<std::string> Home::modal_rows()
{
    if (modal == Modal::Menu)
    {
        return {"Settings", "Add custom entry", "SteamGridDB", "Close Cabinet", "Back"};
    }
    if (modal == Modal::Update)
    {
        if (update_download.valid())
        {
            return {update_stop.stop_requested() ? "Cancelling…" : "Cancel download"};
        }
        return {"Later", "Download and restart"};
    }
    if (modal == Modal::ApiKey)
    {
        return {"API key: " + std::string(key_draft.size(), '*'), "Save key", "Remove key", "Cancel"};
    }
    if (modal == Modal::SteamGrid)
    {
        std::vector<std::string> rows{"Search: " + artwork_query, "Search SteamGridDB"};
        for (const auto& game : artwork_games)
        {
            rows.push_back(game.name);
        }
        rows.push_back("Cancel search");
        return rows;
    }
    if (modal == Modal::Settings)
    {
        return {std::string("Swap confirm/cancel: ") + (swap_confirm_cancel ? "on" : "off"),
                std::string("Dual-screen runner: ") + (dual_screen ? "on" : "off"), "Back"};
    }
    if (modal == Modal::Bios)
    {
        return {"Choose BIOS file", bios_for_import ? (bios_installed ? "Continue import" : "Skip for now") : "Done",
                "Back"};
    }
    if (modal == Modal::Details)
    {
        const auto* selected_game = game();
        const bool running_game = selected_game && selected_game->id == launched_id && process.active();
        const char* primary = running_game ? (process.stopping() ? "Stopping..." : "Stop")
                              : (selected_game && game_file_missing(*selected_game)) ? "Locate file" : "Play";
        std::vector<std::string> result{primary, "Details...",
                                        (selected_game && selected_game->favorite) ? "Remove from favorites" : "Add to favorites",
                                        "Remove from library"};
        if (selected_game && requires_bios(selected_game->system))
        {
            result.push_back("BIOS files");
        }
        result.push_back("Back");
        return result;
    }
    if (modal == Modal::MultiDisc)
    {
        std::vector<std::string> result{"Add disc"};
        for (const auto& disc : discs)
        {
            const auto position = static_cast<int>(result.size());
            result.push_back("Disc " + std::to_string(position) +
                             ((disc_move_origin && choice == position) ? " (moving)  /  " : "  /  ") +
                             disc.filename().string());
        }
        result.push_back("Back");
        return result;
    }
    if (modal == Modal::Edit)
    {
        std::vector<std::string> rows;
        for (auto& row : edit_rows())
        {
            rows.push_back(std::move(row.label));
        }
        return rows;
    }
    if (modal == Modal::Remove)
    {
        return {"Cancel", "Remove from library"};
    }
    if (modal == Modal::Stop)
    {
        return {"Cancel", "Stop"};
    }
    if (modal == Modal::Discard)
    {
        return {"Keep editing", "Discard changes"};
    }
    return {};
}

void Home::navigate(int dx, int dy)
{
    update_layout();
    if (text_field != TextField::None)
    {
        return;
    }
    if (modal == Modal::Browse)
    {
        browser.navigate(dx, dy);
        return;
    }
    if (modal != Modal::None)
    {
        if (modal == Modal::MultiDisc && disc_move_origin)
        {
            move_disc(std::clamp(choice + dy, 1, static_cast<int>(discs.size())));
            return;
        }
        auto rows = modal_rows();
        if (dy && !rows.empty())
        {
            choice = (choice + dy + static_cast<int>(rows.size())) % static_cast<int>(rows.size());
        }
        if (dx && modal == Modal::Edit && choice == 1)
        {
            set_system(dx);
        }
        return;
    }
    if (focus == 0)
    {
        if (dy)
        {
            sidebar = std::clamp(sidebar + dy, 0, system_count() + 2);
            refilter();
        }
        if (dx > 0)
        {
            focus = visible.empty() ? 2 : 1;
        }
    }
    else if (focus == 2)
    {
        if (dx < 0)
        {
            toolbar = std::max(1, toolbar - 1);
        }
        if (dx > 0 && toolbar >= 1)
        {
            toolbar = 2;
        }
        if (dy > 0)
        {
            if (toolbar == 0)
            {
                toolbar = 2;
            }
            else
            {
                focus = visible.empty() ? 0 : 1;
            }
        }
        if (dy < 0)
        {
            if (toolbar >= 2 && can_add_game())
            {
                toolbar = 0;
            }
            else
            {
                focus = 0;
            }
        }
    }
    else
    {
        const int cols = list_view ? 1 : layout.columns;
        if (dx < 0 && (list_view || selected % cols == 0))
        {
            focus = 0;
            return;
        }
        if (dy < 0 && selected < cols)
        {
            focus = 2;
            return;
        }
        if (!visible.empty())
        {
            selected = std::clamp(selected + dx + dy * cols, 0, static_cast<int>(visible.size()) - 1);
        }
    }
}
void Home::back()
{
    if (modal == Modal::Update)
    {
        cancel_update();
        return;
    }
    if (text_field != TextField::None)
    {
        if (text_field == TextField::Search)
        {
            focus = 2;
        }
        stop_text();
        return;
    }
    if (modal == Modal::Browse)
    {
        const auto intent = browser.intent();
        if (intent == BrowsePurpose::Locate)
        {
            modal = locate_from_editor ? Modal::Edit : Modal::Details;
            choice = locate_from_editor ? edit_index(EditAction::Locate) : 0;
            return;
        }
        if (intent == BrowsePurpose::Disc)
        {
            modal = Modal::MultiDisc;
            choice = 0;
            return;
        }
        modal = (intent == BrowsePurpose::Bios) ? Modal::Bios
                : (intent == BrowsePurpose::Core || intent == BrowsePurpose::Content || intent == BrowsePurpose::BoxArt) ? Modal::Edit
                : (intent == BrowsePurpose::Custom) ? Modal::Menu
                                                     : Modal::None;
        choice = intent == BrowsePurpose::BoxArt ? edit_index(EditAction::BoxArt)
                 : intent == BrowsePurpose::Content ? edit_index(EditAction::Content)
                 : intent == BrowsePurpose::Custom ? 1 : 0;
        return;
    }
    if (modal == Modal::CheckArchive)
    {
        archive_commit = {};
        modal = archive_return;
        needs_redraw = true;
        return;
    }
    if (modal == Modal::ApiKey)
    {
        key_draft.clear();
        modal = Modal::Menu;
        choice = 2;
    }
    else if (modal == Modal::SteamGrid)
    {
        ++artwork_generation;
        queued_artwork.clear();
        modal = Modal::Edit;
        choice = edit_index(EditAction::Artwork);
    }
    else if (modal == Modal::Settings)
    {
        modal = Modal::Menu;
        choice = 0;
    }
    else if (modal == Modal::Menu)
    {
        modal = Modal::None;
    }
    else if (modal == Modal::Edit)
    {
        if (dirty)
        {
            modal = Modal::Discard;
            choice = 0;
        }
        else
        {
            close_editor();
        }
    }
    else if (modal == Modal::Discard)
    {
        modal = Modal::Edit;
        choice = 0;
        exit_after_discard = false;
    }
    else if (modal == Modal::Remove || modal == Modal::Stop)
    {
        modal = Modal::Details;
        choice = 0;
    }
    else if (modal == Modal::Bios)
    {
        modal = bios_for_import ? Modal::Edit : Modal::Details;
        choice = bios_for_import ? edit_index(api_key.empty() ? EditAction::Save : EditAction::Artwork) : 0;
    }
    else if (modal == Modal::MultiDisc)
    {
        if (disc_move_origin)
        {
            move_disc(*disc_move_origin);
            disc_move_origin.reset();
            return;
        }
        modal = Modal::Edit;
        choice = edit_index(EditAction::MultiDisc);
    }
    else if (modal == Modal::Details)
    {
        modal = Modal::None;
    }
    else
    {
        focus = 0;
    }
}
void Home::open_menu()
{
    if (modal == Modal::Menu)
    {
        back();
    }
    else if (modal == Modal::None)
    {
        stop_text();
        modal = Modal::Menu;
        choice = 0;
    }
    needs_redraw = true;
}
void Home::request_close()
{
    if (modal == Modal::CheckArchive)
    {
        back();
    }
    if (process.active())
    {
        notify("Quit the game from its menu before closing the library.");
    }
    else if (dirty && (modal == Modal::Edit || modal == Modal::Discard || modal == Modal::SteamGrid ||
                       modal == Modal::MultiDisc ||
                       (modal == Modal::Browse && (browser.intent() == BrowsePurpose::Disc ||
                                                  (browser.intent() == BrowsePurpose::Locate && locate_from_editor)))))
    {
        stop_text();
        modal = Modal::Discard;
        choice = 0;
        exit_after_discard = true;
    }
    else
    {
        running = false;
    }
}
void Home::activate(bool with_controller)
{
    if (modal == Modal::Update)
    {
        if (choice == 1 && !update_download.valid())
        {
            download_update();
        }
        else
        {
            cancel_update();
        }
        return;
    }
    if (modal == Modal::CheckArchive)
    {
        return;
    }
    if (modal == Modal::Menu)
    {
        if (choice == 0)
        {
            modal = Modal::Settings;
            choice = 0;
        }
        else if (choice == 1)
        {
            start_browse(BrowsePurpose::Custom);
        }
        else if (choice == 2)
        {
            key_draft.clear();
            modal = Modal::ApiKey;
            choice = 0;
        }
        else if (choice == 3)
        {
            request_close();
        }
        else
        {
            back();
        }
        return;
    }
    if (text_field != TextField::None)
    {
        stop_text();
        return;
    }
    if (modal == Modal::ApiKey)
    {
        if (choice == 0)
        {
            start_text(TextField::ApiKey);
        }
        else if (choice == 1 || choice == 2)
        {
            if (choice == 1)
            {
                SteamGridDB validate(key_draft);
            }
            const auto directory = fs::path(data_dir) / "steamgriddb";
            fs::create_directories(directory);
            fs::permissions(directory, fs::perms::owner_all);
            const auto next_key = choice == 2 ? std::string{} : key_draft;
            save_storage::write(directory / "key.conf", {{"api_key", next_key}});
            fs::permissions(directory / "key.conf", fs::perms::owner_read | fs::perms::owner_write);
            api_key = next_key;
            back();
            notify(api_key.empty() ? "SteamGridDB key removed" : "SteamGridDB key saved");
        }
        else
        {
            back();
        }
        return;
    }
    if (modal == Modal::SteamGrid)
    {
        if (choice == 0)
        {
            start_text(TextField::Artwork);
        }
        else if (choice == 1)
        {
            fetch_artwork();
        }
        else if (choice - 2 < static_cast<int>(artwork_games.size()))
        {
            fetch_artwork(artwork_games[choice - 2].id);
        }
        else
        {
            back();
        }
        return;
    }
    if (modal == Modal::Settings)
    {
        if (choice == 2)
        {
            back();
            return;
        }
        const bool next_swap = choice == 0 ? !swap_confirm_cancel : swap_confirm_cancel;
        const bool next_dual = choice == 1 ? !dual_screen : dual_screen;
        save_storage::write(fs::path(data_dir) / "home.conf",
                            {{"swap_confirm_cancel", next_swap ? "1" : "0"}, {"dual_screen", next_dual ? "1" : "0"}});
        swap_confirm_cancel = next_swap;
        dual_screen = next_dual;
        block_controller();
        return;
    }
    if (modal == Modal::Bios)
    {
        if (choice == 0)
        {
            start_browse(BrowsePurpose::Bios);
        }
        else if (choice == 1)
        {
            if (bios_for_import)
            {
                finish_import();
            }
            else
            {
                modal = Modal::Details;
                choice = 0;
            }
        }
        else
        {
            back();
        }
        return;
    }
    if (modal == Modal::Browse)
    {
        if (browser.loading() || browser.items().empty())
        {
            return;
        }
        const auto entry = browser.items()[browser.selected()];
        if (entry.directory)
        {
            browser.read_folder(entry.path);
        }
        else
        {
            choose_file(entry.path);
        }
        return;
    }
    if (modal == Modal::Stop)
    {
        if (choice == 1)
        {
            process.stop();
        }
        back();
        return;
    }
    if (modal == Modal::Remove)
    {
        if (choice == 1 && game())
        {
            const auto id = game()->id;
            library.remove(id);
            std::erase_if(all,
                          [&](const Game& entry)
                          {
                              return entry.id == id;
                          });
            recount_systems();
            refilter();
            modal = Modal::None;
            notify("Removed from library. The game file remains untouched.");
        }
        else
        {
            modal = Modal::Details;
            choice = 0;
        }
        return;
    }
    if (modal == Modal::Discard)
    {
        if (choice == 1)
        {
            close_editor();
            if (exit_after_discard)
            {
                running = false;
            }
        }
        else
        {
            modal = Modal::Edit;
            choice = 0;
        }
        exit_after_discard = false;
        return;
    }
    if (modal == Modal::Edit)
    {
        switch (edit_rows().at(choice).action)
        {
        case EditAction::Title:
            start_text(TextField::Title);
            break;
        case EditAction::RunnerFlags:
            start_text(TextField::RunnerFlags);
            break;
        case EditAction::System:
            set_system(1);
            break;
        case EditAction::Core:
            start_browse(BrowsePurpose::Core);
            break;
        case EditAction::Favorite:
            draft.favorite = !draft.favorite;
            dirty = true;
            break;
        case EditAction::BoxArt:
            start_browse(BrowsePurpose::BoxArt);
            break;
        case EditAction::Content:
            start_browse(BrowsePurpose::Content);
            break;
        case EditAction::Locate:
            start_browse(BrowsePurpose::Locate);
            break;
        case EditAction::MultiDisc:
            open_discs();
            break;
        case EditAction::Artwork:
        {
            if (artwork_loading())
            {
                ++artwork_generation;
                queued_artwork.clear();
                notify("Artwork search cancelled");
                return;
            }
            SteamGridDB validate(api_key);
            stop_text();
            modal = Modal::SteamGrid;
            choice = 1;
            artwork_query = draft.title;
            artwork_games.clear();
            fetch_artwork();
            break;
        }
        case EditAction::Save:
            if (!editing && requires_bios(draft.system) &&
                !has_bios(draft.system, fs::path(data_dir) / "system"))
            {
                bios_system = draft.system;
                bios_for_import = true;
                bios_installed = false;
                stop_text();
                modal = Modal::Bios;
                choice = 0;
            }
            else
            {
                finish_import();
            }
            break;
        case EditAction::Cancel:
            back();
            break;
        }
        return;
    }
    if (modal == Modal::MultiDisc)
    {
        if (disc_move_origin)
        {
            toggle_disc_move();
        }
        else if (choice == 0)
        {
            start_browse(BrowsePurpose::Disc);
        }
        else if (choice <= static_cast<int>(discs.size()))
        {
            notify(discs[choice - 1].string());
        }
        else
        {
            back();
        }
        return;
    }
    if (modal == Modal::Details && game())
    {
        if (choice == 0)
        {
            if (process.active() && game()->id == launched_id)
            {
                if (!process.stopping())
                {
                    modal = Modal::Stop;
                    choice = 0;
                }
                return;
            }
            if (game_file_missing(*game()))
            {
                start_browse(BrowsePurpose::Locate);
                return;
            }
            std::vector<std::string> arguments{"--data-dir", data_dir, "--title", game()->title};
            if (swap_confirm_cancel)
            {
                arguments.push_back("--swap-confirm-cancel");
            }
            if (dual_screen)
            {
                arguments.push_back("--dual-screen");
            }
            if (with_controller && library.session_count() < 3)
            {
                arguments.push_back("--show-menu-hint");
            }
            const auto& entry = *game();
            const auto added_discs = (disc_playlist::supports(entry.system) && entry.disc_order.empty())
                                         ? library.added_discs(entry.id) : std::vector<fs::path>{};
            process.start(executable, entry, arguments, added_discs);
            launched_id = game()->id;
            launched_with_controller = with_controller;
            played_recorded = false;
            notify(game()->archive_member.empty() ? "Opening " + game()->title
                                                  : "Preparing game...");
        }
        else if (choice == 1)
        {
            edit_game();
        }
        else if (choice == 2)
        {
            auto changed = *game();
            changed.favorite = !changed.favorite;
            library.set_favorite(changed.id, changed.favorite);
            refresh(changed.id);
            if (!game())
            {
                modal = Modal::None;
            }
        }
        else if (choice == 3)
        {
            modal = Modal::Remove;
            choice = 0;
        }
        else if (choice == 4 && requires_bios(game()->system))
        {
            bios_system = game()->system;
            bios_for_import = false;
            bios_installed = has_bios(bios_system, fs::path(data_dir) / "system");
            modal = Modal::Bios;
            choice = 0;
        }
        else
        {
            modal = Modal::None;
        }
        return;
    }
    if (focus == 2)
    {
        if (toolbar == 0)
        {
            start_browse(BrowsePurpose::Import);
        }
        else if (toolbar == 1)
        {
            start_text(TextField::Search);
        }
        else
        {
            list_view = !list_view;
            first_row = 0;
        }
    }
    else if (focus == 0)
    {
        focus = visible.empty() ? 2 : 1;
    }
    else if (game())
    {
        modal = Modal::Details;
        choice = 0;
    }
}
