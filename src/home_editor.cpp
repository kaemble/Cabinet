#include "home_window.h"
#include "firmware.h"
#include "rom_archive.h"

void Home::start_browse(BrowsePurpose intent)
{
    if (browser.loading())
    {
        return;
    }
    if (intent == BrowsePurpose::Import && !can_add_game())
    {
        notify(sidebar >= 3 ? "Use Add custom entry in the menu to add to Others."
                            : "Select a system before adding a game.");
        return;
    }
    if (intent == BrowsePurpose::Locate)
    {
        locate_from_editor = modal == Modal::Edit;
        const auto& source = locate_from_editor ? draft : *game();
        browser.set_folder(fs::path(source.path).parent_path());
    }
    else if (intent == BrowsePurpose::Disc)
    {
        const auto folder = discs.empty() ? fs::path(draft.path) : discs.back();
        browser.set_folder(folder.parent_path());
    }
    stop_text();
    modal = Modal::Browse;
    browser.start(intent, draft.core, draft.system);
}
void Home::select_system(const std::string& id)
{
    const int index = system_index(id);
    if (index < 0)
    {
        throw std::runtime_error("Unknown system: " + id);
    }
    sidebar = index < system_count() ? index + 3 : 0;
    refilter();
}
void Home::import_file(const fs::path& path, bool custom)
{
    if (!custom && !can_add_game())
    {
        throw std::runtime_error(sidebar >= 3 ? "Use Add custom entry in the menu to add to Others."
                                              : "Select a system before adding a game.");
    }
    if (!fs::is_regular_file(path))
    {
        throw std::runtime_error("Choose an existing game file.");
    }
    stop_text();
    ++artwork_generation;
    queued_artwork.clear();
    boxart.reset();
    draft = {};
    draft_archive.reset();
    draft.path = fs::canonical(path).string();
    draft.title = path.stem().string();
    const auto& selected_system = systems()[custom ? system_index("generic") : sidebar - 3];
    draft.system = selected_system.id;
    draft.core = bundled_core(selected_system).string();
    browser.remember_folder(BrowsePurpose::Import, fs::path(draft.path).parent_path());
    if (draft.system == "generic")
    {
        editing = false;
        dirty = false;
        modal = Modal::Edit;
        choice = edit_index(EditAction::Core);
        browser.set_folder(fs::path(draft.path).parent_path());
        import_artwork();
        return;
    }
    if (rom_archive::is_zip(path))
    {
        browse_archive(path, BrowsePurpose::Import);
        return;
    }
    const auto candidates = identify_systems(path);
    if (std::find(candidates.begin(), candidates.end(), sidebar - 3) == candidates.end())
    {
        throw std::runtime_error("This file format does not match the selected system.");
    }
    if (disc_playlist::supports(draft.system) && disc_playlist::is_playlist(draft.path))
    {
        disc_playlist::files(draft.path);
    }
    editing = false;
    dirty = false;
    modal = Modal::Edit;
    choice = 0;
    browser.set_folder(fs::path(draft.path).parent_path());
    import_artwork();
}
void Home::browse_archive(const fs::path& path, BrowsePurpose intent)
{
    modal = Modal::Browse;
    browser.browse_archive(path, intent, draft.system);
}
void Home::finish_locate(const fs::path& path, const fs::path& member)
{
    const auto file = path.string(), archive_member = member.generic_string();
    if (locate_from_editor)
    {
        draft_archive = member.empty() ? nullptr : browser.archive_listing();
        dirty = dirty || draft.path != file || draft.archive_member != archive_member;
        if (draft.path != file && disc_playlist::is_image(path, draft.system))
        {
            for (auto& disc : draft.disc_order)
            {
                if (disc == draft.path)
                {
                    disc = path;
                    disc_order_changed = true;
                }
            }
        }
        draft.path = file;
        draft.archive_member = archive_member;
        modal = Modal::Edit;
        choice = edit_index(EditAction::Locate);
        return;
    }
    if (!game())
    {
        return;
    }
    const auto before = *game();
    auto changed = before;
    changed.path = file;
    changed.archive_member = archive_member;
    check_archive(changed, &before, member.empty() ? nullptr : browser.archive_listing(),
                  [this, before, changed](const Library::ArchiveValidation* archive)
                  {
                      library.update(changed, {}, archive);
                      process.source_changed(before, changed);
                      refresh(changed.id);
                      modal = Modal::Details;
                      choice = 0;
                      notify("Game file located.");
                  });
}
void Home::choose_file(const fs::path& path)
{
    if (browser.purpose() == BrowsePurpose::Archive)
    {
        if (browser.intent() == BrowsePurpose::Locate)
        {
            finish_locate(browser.current_folder(), path);
            return;
        }
        draft.archive_member = path.generic_string();
        draft_archive = browser.archive_listing();
        draft.title = path.stem().string();
        editing = false;
        dirty = false;
        modal = Modal::Edit;
        choice = 0;
        browser.set_folder(fs::path(draft.path).parent_path());
        import_artwork();
    }
    else if (browser.purpose() == BrowsePurpose::Bios)
    {
        const auto result = install_bios(bios_system, path, fs::path(data_dir) / "system");
        bios_installed = true;
        modal = Modal::Bios;
        choice = 1;
        notify(result);
    }
    else if (browser.purpose() == BrowsePurpose::Import)
    {
        import_file(path);
    }
    else if (browser.purpose() == BrowsePurpose::Disc)
    {
        add_disc(path);
    }
    else if (browser.purpose() == BrowsePurpose::Custom)
    {
        ++artwork_generation;
        queued_artwork.clear();
        boxart.reset();
        draft = {};
        draft_archive.reset();
        draft.system = "generic";
        draft.core = fs::canonical(path).string();
        draft.title = path.stem().string();
        editing = false;
        dirty = false;
        modal = Modal::Edit;
        choice = edit_index(EditAction::Content);
        import_artwork();
    }
    else if (browser.purpose() == BrowsePurpose::Content)
    {
        draft.path = fs::canonical(path).string();
        draft.title = path.stem().string();
        dirty = true;
        modal = Modal::Edit;
        choice = edit_index(EditAction::Save);
        import_artwork();
    }
    else if (browser.purpose() == BrowsePurpose::BoxArt)
    {
        ++artwork_generation;
        queued_artwork.clear();
        boxart.select(path);
        dirty = true;
        modal = Modal::Edit;
        choice = edit_index(EditAction::BoxArt);
    }
    else if (browser.purpose() == BrowsePurpose::Core)
    {
        draft.core = fs::canonical(path).string();
        dirty = true;
        modal = Modal::Edit;
        choice = edit_index(EditAction::Core);
    }
    else
    {
        if (!locate_from_editor && !game())
        {
            return;
        }
        const auto& source = locate_from_editor ? draft : *game();
        const auto resolved = fs::canonical(path);
        if (source.system != "generic" && rom_archive::is_zip(path))
        {
            browser.browse_archive(resolved, BrowsePurpose::Locate, source.system);
            return;
        }
        finish_locate(resolved);
    }
}
void Home::finish_import()
{
    if (artwork_loading())
    {
        notify("Artwork is loading. Select the SteamGridDB row to cancel, or wait before saving.");
        return;
    }
    if (editing)
    {
        parse_runner_flags(draft.runner_flags);
    }
    const auto before = editing ? library.game(draft.id) : std::nullopt;
    check_archive(draft, before ? &*before : nullptr, draft_archive,
                  [this](const Library::ArchiveValidation* archive) { save_import(archive); });
}

void Home::check_archive(const Game& game, const Game* previous,
                         std::shared_ptr<const rom_archive::Listing> listing, ArchiveCommit commit)
{
    if (game.system == "generic" || !rom_archive::is_zip(game.path) ||
        (previous && !Library::source_changed(game, *previous)))
    {
        commit(nullptr);
        return;
    }
    if (archive_task.valid())
    {
        notify("Waiting for the previous ZIP check to finish. Try again shortly.");
        return;
    }
    archive_task = std::async(std::launch::async, [library = &library, game, listing = std::move(listing)]
                              {
                                  return library->inspect_archive(game, listing);
                              });
    archive_commit = std::move(commit);
    archive_return = modal;
    modal = Modal::CheckArchive;
    stop_text();
    hits.clear();
    needs_redraw = true;
}

void Home::poll_archive()
{
    if (!archive_task.valid() || archive_task.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
    {
        return;
    }
    auto commit = std::exchange(archive_commit, {});
    if (!commit)
    {
        archive_task = {};
        return;
    }
    modal = archive_return;
    needs_redraw = true;
    const auto archive = archive_task.get();
    commit(&archive);
}

void Home::save_import(const Library::ArchiveValidation* archive)
{
    bool save_artwork = true;
    if (editing)
    {
        const auto before = library.game(draft.id);
        library.update(draft, disc_order_changed ? std::span<const fs::path>(draft.disc_order) : std::span<const fs::path>{},
                       archive);
        if (before)
        {
            process.source_changed(*before, draft);
        }
    }
    else
    {
        const auto [id, inserted] = library.add(draft, archive);
        draft.id = id;
        save_artwork = inserted;
    }
    // A duplicate import selects the existing entry without overwriting it.
    const auto saved = library.game(draft.id);
    if (!saved)
    {
        throw std::runtime_error("Saved game was not found in the library");
    }
    draft = *saved;
    if (save_artwork)
    {
        boxart.save(draft.save_id);
    }
    ++artwork_generation;
    queued_artwork.clear();
    boxart.reset();
    cache_game(draft);
    sidebar = system_index(draft.system) + 3;
    query.clear();
    refilter(draft.id);
    stop_text();
    modal = Modal::Details;
    choice = 0;
    focus = 1;
    notify(editing ? "Game details saved" : "Game added to your library");
}
void Home::set_system(int direction)
{
    if (draft.system == "generic")
    {
        return;
    }
    int index = system_index(draft.system);
    const int count = static_cast<int>(systems().size()) - 1;
    index = (index < 0) ? ((direction > 0) ? 0 : count - 1) : (index + direction + count) % count;
    draft.system = systems()[index].id;
    draft.core = bundled_core(systems()[index]).string();
    dirty = true;
}
void Home::import_artwork()
{
    artwork_title = draft.title;
    boxart.reset();
    ++artwork_generation;
    queued_artwork.clear();
    if (!api_key.empty())
    {
        queued_artwork = draft.title;
    }
}

void Home::fetch_artwork(std::int64_t game_id, bool automatic)
{
    if (artwork_task.valid())
    {
        notify("A SteamGridDB request is still finishing. Try again shortly.");
        return;
    }
    SteamGridDB client(api_key, artwork_request);
    const auto generation = ++artwork_generation;
    artwork_task_generation = generation;
    const auto title = artwork_query;
    artwork_task = std::async(std::launch::async, [client = std::move(client), generation, title, game_id, automatic]
    {
        ArtworkResult result;
        result.generation = generation;
        result.searching = !automatic && game_id == 0;
        try
        {
            if (result.searching)
            {
                result.games = client.search(title);
            }
            else
            {
                result.image = automatic ? client.import_image(title) : client.image(game_id);
            }
        }
        catch (const std::exception& error)
        {
            result.error = error.what();
        }
        return result;
    });
    needs_redraw = true;
}

void Home::poll_artwork()
{
    if (artwork_task.valid() && artwork_task.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
    {
        auto result = artwork_task.get();
        needs_redraw = true;
        if (result.generation == artwork_generation)
        {
            if (!result.error.empty())
            {
                notify(result.error);
            }
            else if (result.searching && modal == Modal::SteamGrid)
            {
                artwork_games = std::move(result.games);
                if (artwork_games.size() > 5)
                {
                    artwork_games.resize(5);
                }
                choice = artwork_games.empty() ? 1 : 2;
                if (artwork_games.empty())
                {
                    notify("No matching games found on SteamGridDB");
                }
            }
            else if (!result.image.empty())
            {
                try
                {
                    boxart.select_data(result.image);
                    dirty = true;
                    if (modal == Modal::SteamGrid)
                    {
                        modal = Modal::Edit;
                        choice = edit_index(EditAction::Artwork);
                    }
                    logger.write(HomeLogLevel::Info, "SteamGridDB artwork selected"); 
                }
                catch (const std::exception& error)
                {
                    notify(error.what());
                }
            }
        }
    }
    if (!artwork_task.valid() && !queued_artwork.empty())
    {
        artwork_query = std::move(queued_artwork);
        queued_artwork.clear();
        fetch_artwork(0, true);
    }
}

void Home::open_discs()
{
    discs = draft.disc_order.empty() ? disc_playlist::files(draft.path, library.added_discs(draft.id))
                                     : draft.disc_order;
    disc_move_origin.reset();
    modal = Modal::MultiDisc;
    choice = 0;
}

void Home::add_disc(const fs::path& path)
{
    const auto disc = fs::canonical(path);
    if (draft.disc_order.empty() && !disc_playlist::is_playlist(draft.path) &&
        !disc_playlist::is_image(draft.path, draft.system))
    {
        throw std::runtime_error("Link a compatible first disc before adding more discs.");
    }
    if (!fs::is_regular_file(disc) || !disc_playlist::is_image(path, draft.system) ||
        disc.string().find_first_of("\r\n|") != std::string::npos)
    {
        throw std::runtime_error("Choose a compatible disc image.");
    }
    if (disc_playlist::contains(discs, disc))
    {
        throw std::runtime_error("This disc is already listed.");
    }
    discs.push_back(disc);
    stage_discs();
    modal = Modal::MultiDisc;
    choice = static_cast<int>(discs.size());
    notify("Disc added.");
}

void Home::stage_discs()
{
    draft.disc_order = discs;
    disc_order_changed = true;
    dirty = true;
    needs_redraw = true;
}

bool Home::disc_selected() const
{
    return modal == Modal::MultiDisc && choice > 0 && choice <= static_cast<int>(discs.size());
}

void Home::remove_disc()
{
    if (!disc_selected() || disc_move_origin)
    {
        return;
    }
    if (discs.size() == 1)
    {
        notify("Keep at least one disc in the list.");
        return;
    }
    discs.erase(discs.begin() + choice - 1);
    choice = std::min(choice, static_cast<int>(discs.size()));
    stage_discs();
}

void Home::toggle_disc_move()
{
    if (!disc_selected() || discs.size() < 2)
    {
        return;
    }
    if (disc_move_origin)
    {
        if (choice != *disc_move_origin)
        {
            stage_discs();
        }
        disc_move_origin.reset();
    }
    else
    {
        disc_move_origin = choice;
    }
    needs_redraw = true;
}

void Home::move_disc(int destination)
{
    auto from = discs.begin() + choice - 1;
    auto to = discs.begin() + destination - 1;
    if (from < to)
    {
        std::rotate(from, from + 1, to + 1);
    }
    else if (to < from)
    {
        std::rotate(to, from, from + 1);
    }
    choice = destination;
}

void Home::edit_game()
{
    if (!game())
    {
        return;
    }
    draft = *game();
    draft_archive.reset();
    disc_order_changed = false;
    ++artwork_generation;
    queued_artwork.clear();
    boxart.reset();
    editing = true;
    dirty = false;
    modal = Modal::Edit;
    choice = 0;
}
void Home::close_editor()
{
    stop_text();
    ++artwork_generation;
    queued_artwork.clear();
    boxart.reset();
    draft_archive.reset();
    modal = editing ? Modal::Details : Modal::None;
    choice = 0;
}
