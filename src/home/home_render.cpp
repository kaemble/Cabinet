#include "home_window.h"
#include "build_version.h"
#include "firmware.h"
#include "ui_footer.h"
#include <cmath>

namespace
{
constexpr float selection_border = 3;

std::string format_playtime(std::int64_t seconds, bool compact = false)
{
    if (seconds == 0)
    {
        return compact ? "0m" : "0 minutes";
    }
    if (seconds < 60)
    {
        return compact ? "<1m" : "Less than a minute";
    }
    const auto hours = seconds / 3600;
    const auto minutes = (seconds / 60) % 60;
    std::string result;
    if (hours)
    {
        result = std::to_string(hours) + (compact ? "h" : (hours == 1) ? " hour" : " hours");
    }
    if (minutes)
    {
        if (!result.empty())
        {
            result += ' ';
        }
        result += std::to_string(minutes) + (compact ? "m" : (minutes == 1) ? " minute" : " minutes");
    }
    return result;
}
}

std::string Home::footer_description()
{
    switch (modal)
    {
    case Modal::None:
        return process.active() ? (process.stopping() ? "Stopping game..." : process.ready() ? "Game running" : "Preparing game...")
               : game()         ? game()->title
                                : "";
    case Modal::Menu:
        return (choice == 0)   ? "Miscelaneous settings"
               : (choice == 2) ? "Set up SteamGridDB to automatically download box art"
                               : "";
    case Modal::Settings:
        return (choice == 0)   ? "Swap the gamepad buttons for menu confirm and cancel"
               : (choice == 1) ? "Open a second game window for the bottom DS or 3DS screen"
                               : "";
    case Modal::ApiKey:
        return (choice == 0)   ? "Enter your SteamGridDB API key"
               : (choice == 1) ? "Save this key for future artwork searches"
               : (choice == 2) ? "Remove the saved key and disable artwork searches"
                               : "";
    case Modal::SteamGrid:
        return (choice == 0)   ? "Edit the game title to search for"
               : (choice == 1) ? "Find matching games on SteamGridDB"
               : (choice >= 2 && choice < static_cast<int>(artwork_games.size()) + 2)
                   ? "Download box art for this game"
                   : "";
    case Modal::Details:
        if (choice == 0 && game())
        {
            return (process.active() && game()->id == launched_id) ? "Stop this game's running session"
                   : game_file_missing(*game()) ? "Find the game file"
                                               : "";
        }
        return (choice == 1)   ? "Edit this game's title, artwork, launch options, etc."
               : (choice == 3) ? "Remove the library entry; keep game files and saves"
               : (choice == 4 && game() && requires_bios(game()->system))
                   ? "Check and install a BIOS file for this system"
                               : "";
    case Modal::Edit:
    {
        const auto rows = edit_rows();
        if (choice < 0 || choice >= static_cast<int>(rows.size()))
        {
            return "";
        }
        switch (rows[choice].action)
        {
        case EditAction::Title:
            return "Edit game's title";
        case EditAction::System:
            return draft.system == "generic" ? "Custom entries use the Others system"
                                             : "Change the system and its default core";
        case EditAction::Core:
            return "Choose the core used to run this game";
        case EditAction::BoxArt:
            return "Choose a local image for this game's box art";
        case EditAction::Content:
            return "Choose a game file, or leave empty to run without content";
        case EditAction::Artwork:
            return artwork_loading() ? "Cancel the current artwork search" : "Search SteamGridDB for box art";
        case EditAction::RunnerFlags:
            return "Command-line options passed to the runner for this game";
        case EditAction::Locate:
            return "Choose a new location for this game's file";
        case EditAction::MultiDisc:
            return "Add, remove, or reorder discs for this game";
        case EditAction::Save:
            return editing ? "Save the changes to this library entry" : "Add this game with the selected settings";
        case EditAction::Favorite:
        case EditAction::Cancel:
            return "";
        }
        return "";
    }
    case Modal::MultiDisc:
        return disc_move_origin ? "Move the disc, then confirm to keep the order"
               : choice == 0 ? "Add another disc image to this game"
               : disc_selected() ? "Select to show the disc's full path"
                                 : "";
    case Modal::Bios:
        return (choice == 1 && bios_for_import && !bios_installed)
                   ? "Add the game now and install its BIOS later"
                   : "";
    case Modal::Browse:
        if (browser.loading())
        {
            return "Reading folder...";
        }
        switch (browser.intent())
        {
        case BrowsePurpose::Core:
        case BrowsePurpose::Custom:
            return "Choose a libretro core library";
        case BrowsePurpose::Content:
            return "Choose the game file to run with this core";
        case BrowsePurpose::Locate:
            return "Choose the new location of this game's file";
        default:
            return "";
        }
    case Modal::CheckArchive:
        return "Checking that the selected core can open this game";
    case Modal::Update:
    case Modal::Remove:
    case Modal::Stop:
    case Modal::Discard:
        return "";
    }
    return "";
}

void Home::draw_text_input(const SDL_FRect& rect)
{
    text_rect = rect;
    const auto value = text_field == TextField::ApiKey ? std::string(key_draft.size(), '*') : input_value();
    const auto prefix = input_prefix();
    const int size = layout.body;
    const float y = rect.y + (rect.h - size) / 2 - size * .15f;
    const float prefix_width = text.width(prefix, size);
    const float left = rect.x + layout.gap + prefix_width;
    const float width = std::max(1.0f, rect.w - layout.gap * 2 - prefix_width);
    const float caret = text.width(value.substr(0, text_edit.position()), size);
    const float total = text.width(value, size);
    const auto [first, last] = text_edit.selection();
    const float selection_start = text.width(value.substr(0, first), size);
    const float selection_end = text.width(value.substr(0, last), size);
    const float visible_width = std::max(1.0f, width - 2);
    text_scroll = std::clamp(text_scroll, std::max(0.0f, caret - visible_width), caret);
    if (first != last && selection_end - selection_start <= visible_width)
    {
        text_scroll = std::clamp(text_scroll, std::max(0.0f, selection_end - visible_width), selection_start);
    }
    text_scroll = std::min(text_scroll, std::max(0.0f, total - visible_width));
    label(rect.x + layout.gap, y, prefix, size, ink, rect.w - layout.gap * 2);
    const bool clipped = SDL_RenderClipEnabled(renderer);
    SDL_Rect previous{};
    SDL_GetRenderClipRect(renderer, &previous);
    SDL_Rect clip{static_cast<int>(std::ceil(left)), static_cast<int>(rect.y),
                  static_cast<int>(width), static_cast<int>(rect.h)};
    if (clipped)
    {
        SDL_GetRectIntersection(&clip, &previous, &clip);
    }
    SDL_SetRenderClipRect(renderer, &clip);
    if (first != last)
    {
        box({left + selection_start - text_scroll, y - 1, selection_end - selection_start,
             static_cast<float>(size + 4)}, accent);
    }
    label(left - text_scroll, y, value, size, ink, 100000);
    if (caret_visible)
    {
        box({left + caret - text_scroll, y, 1.5f, static_cast<float>(size + 2)}, ink);
    }
    SDL_SetRenderClipRect(renderer, clipped ? &previous : nullptr);
    const SDL_Rect input_area{static_cast<int>(left), static_cast<int>(rect.y),
                              static_cast<int>(width), static_cast<int>(rect.h)};
    SDL_SetTextInputArea(window, &input_area, static_cast<int>(caret - text_scroll));
}

void Home::box(SDL_FRect rect, SDL_Color color)
{
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);
    SDL_RenderFillRect(renderer, &rect);
}
void Home::button(SDL_FRect rect, const std::string& title, bool active, int kind, int index, const std::string& icon,
                  int text_size)
{
    if (active)
    {
        if (kind == 0 && (focus != 0 || modal != Modal::None))
        {
            box(rect, {40, 49, 71, 255});
        }
        else
        {
            box(rect, accent);
            box({rect.x + selection_border, rect.y + selection_border,
                 rect.w - 2 * selection_border, rect.h - 2 * selection_border}, {40, 49, 71, 255});
        }
    }
    else
    {
        box(rect, {38, 38, 38, 255});
    }
    const SDL_Color color = active ? ink : muted;
    const int size = text_size > 0 ? text_size : layout.body;
    const float icon_size = size * 1.3f;
    const float inset = icon.empty() ? 0 : icon_size + layout.gap;
    if (!icon.empty())
    {
        text.icon(rect.x + layout.gap, rect.y + (rect.h - icon_size) / 2, icon_size, icon);
    }
    if (text_field != TextField::None && input_field(kind, index) == text_field)
    {
        draw_text_input(rect);
    }
    else
    {
        label(rect.x + layout.gap + inset, rect.y + (rect.h - size) / 2 - size * .15f, title, size, color,
              rect.w - inset - ((kind == 0 && index >= 3) ? layout.gap * 3 : layout.gap * 2));
    }
    hits.push_back({rect, kind, index});
}

void Home::Layout::resize(int window_width, int window_height)
{
    width = static_cast<float>(window_width);
    height = static_cast<float>(window_height);
    const float scale = std::min(window_width / 1280.0f, window_height / 720.0f);
    body = std::max(18, static_cast<int>(18 * scale));
    const Footer footer(width, height);
    small = footer.text_size;
    heading = std::max(24, static_cast<int>(32 * scale));
    gap = std::max(12.0f, 12 * scale);
    bar_height = footer.bar_height;
    side = window_width * .20f;
    left = side + gap;
    content = width - left - gap;
    header_height = std::max(48.0f, heading * 1.25f);
    toolbar_height = std::max(40.0f, body * 2.4f);
    grid_top = gap * 3 + header_height + toolbar_height;
    row_height = body * 3 + gap / 2;
    system_height = body * 1.9f;
    systems_top = gap * 4 + body * 2 + 3 * (system_height + compact_row_gap);
    columns =
        std::max(1, static_cast<int>((content + gap) / (std::max(240.0f, 190 * scale) + gap)));
    const float available = height - bar_height - grid_top - gap;
    const float caption_height = gap + body + std::max(12, body * 2 / 3) + 4;
    const float cell_width = (content - (columns - 1) * gap) / columns;
    card_width = std::min(cell_width, std::max(1.0f, available - caption_height));
    card_height = card_width + caption_height;
    grid_rows = std::max(1, static_cast<int>((available + gap) / (card_height + gap)));
    list_rows =
        std::max(1, static_cast<int>((available - body - gap / 2) / (row_height + gap / 2)));
}

void Home::update_layout()
{
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 || height <= 0)
    {
        return;
    }
    if (width != layout.width || height != layout.height)
    {
        measured_playtime_width = 0;
    }
    layout.resize(width, height);
    // Layout uses window points; SDL maps these to all available output pixels.
    if (renderer)
    {
        SDL_SetRenderLogicalPresentation(renderer, width, height, SDL_LOGICAL_PRESENTATION_STRETCH);
    }
    const float view_height = layout.height - layout.bar_height;
    const float system_stride = layout.system_height + Layout::compact_row_gap;
    const float total_height = layout.systems_top + system_count() * system_stride + layout.gap;
    if (sidebar_tracked != sidebar || sidebar_view_height != view_height)
    {
        const float selected_y = (sidebar < 3) ? layout.gap * 2 + layout.body + sidebar * system_stride
                                               : layout.systems_top + (sidebar - 3) * system_stride;
        if (selected_y < sidebar_scroll + layout.gap)
        {
            sidebar_scroll = selected_y - layout.gap;
        }
        if (selected_y + layout.system_height > sidebar_scroll + view_height - layout.gap)
        {
            sidebar_scroll = selected_y + layout.system_height - view_height + layout.gap;
        }
        if (sidebar == 0)
        {
            sidebar_scroll = 0;
        }
        sidebar_tracked = sidebar;
        sidebar_view_height = view_height;
    }
    sidebar_scroll = std::clamp(sidebar_scroll, 0.0f, std::max(0.0f, total_height - view_height));
}

void Home::draw()
{
    update_layout();
    const auto& l = layout;
    hits.clear();
    SDL_SetRenderDrawColor(renderer, 24, 24, 24, 255);
    SDL_RenderClear(renderer);
    const float bottom = l.height - l.bar_height, right = l.width - l.gap;
    box({0, 0, l.side, bottom}, {32, 32, 32, 255});
    const float side_width = std::max(1.0f, l.side - l.gap * 2);
    const SDL_Rect sidebar_clip{0, 0, static_cast<int>(l.side), static_cast<int>(bottom)};
    SDL_SetRenderClipRect(renderer, &sidebar_clip);
    label(l.gap * 2, l.gap - sidebar_scroll, "LIBRARY", std::max(11, l.body * 2 / 3), muted, side_width);
    const std::array<std::string, 3> filters{"All games", "Favorites", "Recently played"};
    const float system_stride = l.system_height + Layout::compact_row_gap;
    for (int i = 0; i < 3; ++i)
    {
        button({l.gap, l.gap * 2 + l.body + i * system_stride - sidebar_scroll, side_width, l.system_height},
               filters[i], sidebar == i, 0, i);
    }
    label(l.gap * 2, l.systems_top - l.body - l.gap - sidebar_scroll, "SYSTEMS", std::max(11, l.body * 2 / 3), muted,
          side_width);
    for (int i = 0; i < system_count(); ++i)
    {
        const auto& system = systems()[i];
        const auto found = system_counts.find(system.id);
        const int count = found == system_counts.end() ? 0 : found->second;
        std::string name = (l.side < 200) ? system.short_name : system.name;
        if (name.size() > 24)
        {
            name = system.short_name == "GB / GBC" ? "Game Boy / Color"
                   : system.short_name == "NES"    ? "Nintendo/Famicom"
                   : system.short_name == "MD"     ? "Genesis/Mega Drive"
                                                   : "TurboGrafx/PC Engine";
        }
        const float y = l.systems_top + i * system_stride - sidebar_scroll;
        button({l.gap, y, side_width, l.system_height}, name, sidebar == i + 3, 0, i + 3);
        label(l.gap + side_width - l.gap * 1.6f, y + (l.system_height - l.body) / 2, std::to_string(count),
              std::max(11, l.body * 2 / 3), muted, l.gap * 1.5f);
    }
    SDL_SetRenderClipRect(renderer, nullptr);
    // Hit targets obey the same clipping as the scrolling pane.
    for (auto& hit : hits)
    {
        const float end = std::clamp(hit.rect.y + hit.rect.h, 0.0f, bottom);
        hit.rect.y = std::clamp(hit.rect.y, 0.0f, bottom);
        hit.rect.h = std::max(0.0f, end - hit.rect.y);
    }
    const float sidebar_total = l.systems_top + system_count() * system_stride + l.gap;
    if (sidebar_total > bottom)
    {
        const float track_height = bottom - 8;
        const float thumb = track_height * bottom / sidebar_total;
        const float x = l.side - l.gap / 2 - 2.5f;
        box({x, 4 + (track_height - thumb) * sidebar_scroll / (sidebar_total - bottom), 5, thumb}, {96, 96, 96, 255});
        hits.push_back({{l.side - l.gap, 0, l.gap, bottom}, 7, 0});
    }
    auto scrollbar = [&](float x, float y, float height, int total, int shown, int first, int kind, int stride)
    {
        if (total <= shown)
        {
            return;
        }
        const float thumb = std::max(16.0f, height * shown / total);
        box({x, y + (height - thumb) * first / (total - shown), 5, thumb}, {96, 96, 96, 255});
        for (int i = 0; i < total; ++i)
        {
            hits.push_back({{x - 3, y + height * i / total, 11, height / total}, kind, i * stride});
        }
    };
    const std::string title = (sidebar >= 3) ? systems()[sidebar - 3].name : filters[sidebar];
    const bool show_add = can_add_game();
    const float add_width = show_add ? text.width("+ Add game", l.body) + l.gap * 2 : 0;
    label(l.left + l.gap, l.gap, title, l.heading, ink,
          show_add ? l.content - add_width - l.gap * 2 : l.content - l.gap);
    if (show_add)
    {
        button({right - add_width, l.gap, add_width, l.header_height}, "+ Add game", focus == 2 && toolbar == 0, 2, 0);
    }
    const float toolbar_y = l.gap * 2 + l.header_height;
    const float view_size = l.toolbar_height;
    button({l.left, toolbar_y, l.content - view_size - l.gap, l.toolbar_height},
           query.empty() ? "Search..." : query,
           text_field == TextField::Search || (focus == 2 && toolbar == 1), 2, 1);
    {
        const int view = list_view ? 0 : 1;
        const float x = right - view_size;
        button({x, toolbar_y, view_size, view_size}, "", focus == 2 && toolbar == 2, 2, 2);
        const float unit = view_size / 7;
        const SDL_Color color = (focus == 2 && toolbar == 2) ? ink : muted;
        if (view == 0)
        {
            for (int row = 0; row < 2; ++row)
            {
                for (int col = 0; col < 2; ++col)
                {
                    box({x + unit * (1.5f + col * 2.2f), toolbar_y + unit * (1.5f + row * 2.2f), unit * 1.8f,
                         unit * 1.8f},
                        color);
                }
            }
        }
        else
        {
            for (int row = 0; row < 3; ++row)
            {
                box({x + unit * 1.3f, toolbar_y + unit * (1.4f + row * 1.5f), unit, unit}, color);
                box({x + unit * 2.8f, toolbar_y + unit * (1.6f + row * 1.5f), unit * 2.8f, unit * .6f}, color);
            }
        }
    }
    if (visible.empty())
    {
        const float y = l.grid_top + l.gap;
        label(l.left + l.gap, y, all.empty() ? "Your collection starts here" : "No games in this view", l.body, ink,
              l.content - l.gap * 2);
        label(l.left + l.gap, y + l.body * 2,
              (sidebar < 3 && all.empty()) ? "Select a system to add your first game."
              : all.empty()                ? "Add a game file to build your library."
                                           : "Try another system, filter, or search.",
              l.body, muted, l.content - l.gap * 2);
    }
    else
    {
        const int cols = list_view ? 1 : l.columns, rows = list_view ? l.list_rows : l.grid_rows;
        const float cell_width = (l.content - (cols - 1) * l.gap) / cols;
        const float card_width = l.card_width;
        int row = selected / cols;
        if (row < first_row)
        {
            first_row = row;
        }
        if (row >= first_row + rows)
        {
            first_row = row - rows + 1;
        }
        first_row = std::clamp(first_row, 0, std::max(0, (static_cast<int>(visible.size()) + cols - 1) / cols - rows));
        const int detail = std::max(12, l.body * 2 / 3);
        const int metadata = l.body * 5 / 6;
        const float preview = l.row_height - 2 * selection_border;
        const float title_x = l.left + l.row_height + l.gap / 2;
        const float system_width = l.content * .24f;
        if (list_view && !measured_playtime_width)
        {
            measured_playtime_width = l.body * 6;
            for (const auto& g : visible)
            {
                const float width = text.width(format_playtime(g.playtime), metadata);
                measured_playtime_width = std::max(measured_playtime_width, width);
            }
        }
        const float playtime_width = std::min(measured_playtime_width, l.content * .24f);
        const float playtime_x = right - l.gap - playtime_width;
        const float system_x = playtime_x - l.gap - system_width;
        if (list_view)
        {
            label(title_x, l.grid_top, "Title", metadata, muted, system_x - title_x - l.gap);
            label(system_x, l.grid_top, "System", metadata, muted, system_width);
            label(playtime_x, l.grid_top, "Playtime", metadata, muted, playtime_width);
        }
        // Navigation counts complete rows, but drawing also includes the next
        // row wherever it intersects the pane, as a preview of more games.
        const SDL_Rect library_clip{static_cast<int>(l.left), static_cast<int>(l.grid_top), static_cast<int>(l.content),
                                    static_cast<int>(bottom - l.grid_top)};
        SDL_SetRenderClipRect(renderer, &library_clip);
        const std::size_t first_game_hit = hits.size();
        const float top = list_view ? l.grid_top + l.body + l.gap : l.grid_top;
        const float row_step = list_view ? l.row_height + l.gap / 2 : l.card_height + l.gap;
        for (int i = first_row * cols; i < static_cast<int>(visible.size()); ++i)
        {
            const float y = top + (i / cols - first_row) * row_step;
            if (y >= bottom)
            {
                break;
            }
            const auto& g = visible[i];
            int sys = system_index(g.system);
            const bool missing = game_file_missing(g), active = i == selected && focus == 1;
            const std::string system = (sys < 0) ? "Unknown system" : systems()[sys].short_name;
            if (list_view)
            {
                button({l.left, y, l.content, l.row_height}, "", active, 1, i);
                const SDL_FRect image{l.left + selection_border, y + selection_border, preview, preview};
                if (!boxart.draw(g.save_id, image))
                {
                    text.icon(image.x, image.y, preview, "placeholder");
                }
                const float center = y + l.row_height / 2;
                const float title_width = system_x - l.gap - title_x - (g.favorite ? l.body + l.gap / 2 : 0);
                label(title_x, center - l.body * .65f - (missing ? detail * .7f : 0), g.title, l.body, ink, title_width);
                if (missing)
                {
                    label(title_x, center + 3, "File missing", detail, muted, title_width);
                }
                if (g.favorite)
                {
                    text.icon(system_x - l.gap - l.body, center - l.body / 2.0f, l.body, "star");
                }
                const float metadata_y = center - metadata * .65f;
                const bool full_name = (sys >= 0) && (text.width(systems()[sys].name, metadata) <= system_width);
                label(system_x, metadata_y, full_name ? systems()[sys].name : system, metadata, muted, system_width);
                label(playtime_x, metadata_y, format_playtime(g.playtime, measured_playtime_width > playtime_width),
                      metadata, muted, playtime_width);
            }
            else
            {
                const float x = l.left + (i % cols) * (cell_width + l.gap);
                SDL_FRect rect{x, y, card_width, l.card_height};
                if (active)
                {
                    button(rect, "", true, 1, i);
                }
                else
                {
                    hits.push_back({rect, 1, i});
                }
                const float art = l.grid_art_size();
                const SDL_FRect image{x + l.gap, y + l.gap, art, art};
                if (!boxart.draw(g.save_id, image))
                {
                    text.icon(image.x, image.y, art, "placeholder");
                }
                if (g.favorite)
                {
                    const float star_size = l.body * 1.3f;
                    text.icon(rect.x + rect.w - l.gap - star_size, rect.y + l.gap, star_size, "star");
                }
                grid_titles.draw(x + l.gap, y + l.card_height - l.gap - l.body - detail - 4, g.title, l.body, ink, art);
                label(x + l.gap, y + l.card_height - l.gap - detail, missing ? "File missing" : system, detail, muted, art);
            }
        }
        SDL_SetRenderClipRect(renderer, nullptr);
        for (std::size_t i = first_game_hit; i < hits.size(); ++i)
        {
            hits[i].rect.h = std::max(0.0f, std::min(hits[i].rect.h, bottom - hits[i].rect.y));
        }
        scrollbar(l.width - l.gap / 2 - 2.5f, l.grid_top, bottom - l.grid_top - l.gap,
                  (static_cast<int>(visible.size()) + cols - 1) / cols, rows, first_row, 8, cols);
    }
    if (modal != Modal::None)
    {
        draw_modal();
    }
    const Footer footer(l.width, l.height);
    const bool compact = footer.compact;
    std::vector<FooterPrompt> prompts;
    if (pad && can_clear_search())
    {
        prompts.push_back({"controller_buttons_north", "Clear", 9});
    }
    if (modal == Modal::None || modal == Modal::Menu)
    {
        prompts.push_back({pad ? "controller_start" : "keyboard_escape", "Menu", 10});
    }
    if (modal == Modal::Browse)
    {
        prompts.push_back({pad ? "controller_dpad_horizontal" : "keyboard_arrows_horizontal",
                           compact ? "Letter" : "Jump by letter", -1});
    }
    if (modal == Modal::Edit && text_field == TextField::None && choice == 1 && draft.system != "generic")
    {
        prompts.push_back({pad ? "controller_dpad_horizontal" : "keyboard_arrows_horizontal",
                           compact ? "Change" : "Change system", -1});
    }
    if (text_field != TextField::None && text_field != TextField::Search)
    {
        prompts.push_back({"keyboard_arrows_horizontal", compact ? "Move" : "Move cursor", -1});
    }
    if (modal == Modal::MultiDisc && disc_move_origin)
    {
        prompts.push_back({pad ? "controller_dpad_vertical" : "keyboard_arrows_vertical", "Move", -1});
    }
    else if (disc_selected() && discs.size() > 1)
    {
        prompts.push_back({pad ? "controller_buttons_north" : "keyboard_delete", "Remove", 11});
        prompts.push_back({pad ? "controller_buttons_west" : "keyboard_m", "Move", 12});
    }
    prompts.push_back({pad ? (swap_confirm_cancel ? "controller_buttons_south" : "controller_buttons_east")
                          : "keyboard_escape",
                       disc_move_origin && modal == Modal::MultiDisc ? "Cancel move"
                           : (modal == Modal::Browse || modal == Modal::CheckArchive || modal == Modal::Update)
                               ? "Cancel" : "Back", 5});
    if (modal != Modal::CheckArchive)
    {
        prompts.push_back({pad ? (swap_confirm_cancel ? "controller_buttons_east" : "controller_buttons_south")
                              : "keyboard_enter",
                           (text_field != TextField::None || (modal == Modal::MultiDisc && disc_move_origin))
                               ? "Done" : modal == Modal::Browse ? "Open" : "Select", 6});
    }
    footer.draw(renderer, text, footer_description(), prompts,
                [&](SDL_FRect rect, int action) { hits.push_back({rect, action, 0}); });
    if (!message.empty() && SDL_GetTicks() < message_until)
    {
        const float width = l.content - l.gap * 2;
        std::vector<std::string> lines;
        std::string line;
        const char* next = message.c_str();
        while (*next)
        {
            const char* begin = next;
            const auto code = SDL_StepUTF8(&next, nullptr);
            if (code == '\n')
            {
                lines.push_back(line);
                line.clear();
                continue;
            }
            const std::string character(begin, next);
            if (line.empty() && (code == ' ' || code == '\t'))
            {
                continue;
            }
            if (!line.empty() && text.width(line + character, l.body) > width)
            {
                const auto space = line.find_last_of(" \t");
                if (space == std::string::npos)
                {
                    lines.push_back(line);
                    line.clear();
                }
                else
                {
                    lines.push_back(line.substr(0, space));
                    line.erase(0, space + 1);
                }
                if (line.empty() && (code == ' ' || code == '\t'))
                {
                    continue;
                }
            }
            line += character;
        }
        if (!line.empty() || lines.empty())
        {
            lines.push_back(line);
        }
        const float line_height = l.body * 1.35f;
        const float text_height = l.body + (lines.size() - 1) * line_height;
        const float height = std::max(l.toolbar_height, text_height + l.gap * 2);
        const float top = bottom - height - l.gap;
        box({l.left, top, l.content, height}, {48, 48, 48, 255});
        float y = top + (height - text_height) / 2 - l.body * .15f;
        for (const auto& value : lines)
        {
            label(l.left + l.gap, y, value, l.body, ink, width);
            y += line_height;
        }
    }
}

void Home::draw_modal()
{
    hits.clear();
    const auto purpose = browser.purpose();
    const float available_height = layout.height - layout.bar_height - layout.gap * 2;
    const bool details = modal == Modal::Details;
    const bool editor = modal == Modal::Edit;
    const Game* details_game = details ? game() : nullptr;
    const std::string title = (modal == Modal::Menu) ? "Cabinet menu"
                            : (modal == Modal::Settings) ? "Home settings"
                            : (modal == Modal::Update) ? (update_download.valid() ? "Downloading update…" : "Update available")
                            : (modal == Modal::ApiKey) ? "SteamGridDB API key"
                            : (modal == Modal::SteamGrid) ? "Find SteamGridDB box art"
                            : (modal == Modal::MultiDisc) ? "Multi-disc"
                            : (modal == Modal::Bios) ? (bios_system == "psx" ? "PlayStation BIOS"
                                                       : bios_system == "ps2" ? "PlayStation 2 BIOS" : "Sega Saturn BIOS")
                            : (modal == Modal::Browse)
                                ? ((purpose == BrowsePurpose::Archive) ? "Choose a ROM inside the ZIP"
                                   : (purpose == BrowsePurpose::Bios)  ? "Choose a BIOS file"
                                   : (purpose == BrowsePurpose::BoxArt) ? "Choose box art"
                                   : (purpose == BrowsePurpose::Core || purpose == BrowsePurpose::Custom) ? "Choose a core"
                                   : (purpose == BrowsePurpose::Content) ? "Choose a ROM"
                                   : (purpose == BrowsePurpose::Disc) ? "Choose a disc"
                                                                       : "Choose a file")
                            : (modal == Modal::CheckArchive) ? "Checking ZIP and core…"
                            : editor ? editing ? "Details" : "Add to library"
                            : (modal == Modal::Remove) ? "Remove this game?"
                            : (modal == Modal::Stop) ? "Stop this game?"
                            : (modal == Modal::Discard) ? "Discard changes?"
                                                       : (details_game ? details_game->title : "Game details");
    constexpr float units = 5;
    constexpr float spacing = 2 * units;
    constexpr float padding = 3 * units;
    // Size controls for the tallest editor so spacing stays consistent between dialogs.
    const float scale = std::min(layout.body / 16.0f, available_height / 664.0f);
    const float dialog_width = layout.width * 0.75f;
    const int title_size = 26;
    constexpr float action_height = 38;
    constexpr float action_stride = action_height + spacing;
    const auto rows = modal_rows();
    auto font_size = [scale](int size)
    {
        return std::max(14, static_cast<int>(size * scale));
    };
    struct MessageLine
    {
        std::string text;
        int size;
        SDL_Color color = muted;
    };
    std::vector<MessageLine> message;
    if (modal == Modal::Menu)
    {
        message = {{std::string("Cabinet ") + cabinet_build::version, 16}};
    }
    else if (modal == Modal::Update)
    {
        constexpr std::uint64_t mib = 1024 * 1024;
        const auto size = update_release->size;
        const auto size_label = size < mib ? "Less than 1 MiB" : std::to_string(size / mib) + " MiB";
        message = {{"Cabinet " + update_release->tag + " · " + size_label, 16}};
    }
    else if (modal == Modal::Remove)
    {
        message = {{"This removes the library entry only.", 18, ink},
                   {"Your game file and save states will not be deleted.", 15}};
    }
    else if (modal == Modal::Stop)
    {
        message = {{"Any unsaved progress may be lost.", 16}};
    }
    else if (modal == Modal::Discard)
    {
        message = {{"Your changes to these details have not been saved.", 16}};
    }
    else if (modal == Modal::Bios)
    {
        message = {{bios_installed ? "A compatible BIOS is installed." : "This system requires a BIOS file to run games.", 16, ink},
                   {bios_system == "psx" ? "Select an unmodified PlayStation BIOS (512 KiB)."
                    : bios_system == "ps2" ? "Select a complete PS2 BIOS dump (4–8 MiB)."
                                           : "Select sega_101.bin (Japan) or mpr-17933.bin (US/Europe).", 14},
                   {"The BIOS is checked and copied to Cabinet's system folder.", 14},
                   {"Other game regions may need another BIOS. Add more here later.", 13}};
    }
    else if (modal == Modal::ApiKey)
    {
        message = {{"Get a key at steamgriddb.com/profile/preferences/api", 14},
                   {api_key.empty() ? "No key configured." : "A key is saved. Enter a new key to replace it.", 14},
                   {"Stored locally with access restricted to your user account.", 14}};
    }
    else if (modal == Modal::SteamGrid)
    {
        message = {{"Choose a game. Alternate square covers are preferred.", 14},
                   {artwork_task.valid() ? "Loading from SteamGridDB..." : "Search by title, then choose a matching game.", 14}};
    }
    const float body_top = padding + font_size(title_size) / scale + padding;
    const int visible_rows = modal == Modal::MultiDisc
                                 ? std::max(1, static_cast<int>((available_height / scale - body_top - padding + spacing) /
                                                               action_stride))
                                 : std::max(1, static_cast<int>(rows.size()));
    const int first_action = modal == Modal::MultiDisc ? choice / visible_rows * visible_rows : 0;
    const int last_action = std::min(first_action + visible_rows, static_cast<int>(rows.size()));
    const float actions_height = action_height + (last_action - first_action - 1) * action_stride;
    float actions_after_message = body_top;
    for (const auto& line : message)
    {
        actions_after_message += font_size(line.size) / scale + spacing;
    }
    const float dw = dialog_width / scale;
    const float inner = dw - 2 * padding;
    float cover_size = 88;
    float header_height = 0;
    if (details)
    {
        const float available_cover_height = available_height / scale - 3 * padding - actions_height;
        cover_size = std::min(dw / 3, available_cover_height);
        header_height = cover_size;
    }
    const float path_top = body_top;
    float guidance_y = path_top + 2 * spacing;
    float editor_line_step = 0;
    std::vector<std::string> editor_path_lines;
    if (editor)
    {
        const std::string path = (editing && draft.path.empty()) ? "No ROM (runs without content)"
                               : draft.path + (draft.archive_member.empty() ? "" : " / " + draft.archive_member);
        const float editor_max_cover_size = std::max(cover_size, dw / 3);
        const int path_size = std::max(14, static_cast<int>(12 * scale));
        editor_line_step = std::max(2 * spacing, path_size / scale + spacing);
        if (editing)
        {
            const float header_bottom = std::min(available_height / scale - 2 * padding - actions_height,
                                                 padding + editor_max_cover_size);
            const float last_path_y = header_bottom - 3 * editor_line_step;
            float y = path_top;
            const char* start = path.c_str();
            const char* next = start;
            // Reserve space for the preview before wrapping the path that determines its height.
            const float path_width = std::max(1.0f, inner - editor_max_cover_size - padding);
            while (*next && y + editor_line_step <= last_path_y)
            {
                const char* end = next;
                SDL_StepUTF8(&next, nullptr);
                if (end > start && text.width(std::string(start, next), path_size) > path_width * scale)
                {
                    editor_path_lines.emplace_back(start, end);
                    y += editor_line_step;
                    start = end;
                }
            }
            editor_path_lines.emplace_back(start);
            guidance_y = y + 2 * editor_line_step;
        }
        else
        {
            editor_path_lines.push_back(path);
        }
        header_height = std::max(cover_size, guidance_y + editor_line_step - padding);
        cover_size = std::min(header_height, editor_max_cover_size);
    }
    const float cover_text_width = std::max(1.0f, inner - cover_size - padding);
    const bool missing_file = details_game && game_file_missing(*details_game);
    const float details_stride = font_size(14) / scale + spacing;
    const float details_text_bottom = body_top + (missing_file ? 3 : 2) * details_stride - spacing;
    const float cover_action_top = padding + (details ? std::max(padding + header_height, details_text_bottom)
                                                      : padding + header_height);
    const float body_stride = font_size(16) / scale + spacing;
    const float action_top = (details || editor) ? cover_action_top : actions_after_message;
    const float dh = (modal == Modal::Browse) ? available_height / scale : action_top + actions_height + padding;
    const float left = (layout.width - dialog_width) / 2;
    const float top = (layout.height - layout.bar_height - dh * scale) / 2;
    auto line = [&](float y, const std::string& value, int size, SDL_Color color = ink, float max_width = 0)
    {
        label(left + padding * scale, top + y * scale, value, font_size(size), color,
              (max_width > 0 ? max_width : inner) * scale);
    };
    const int action_text_size = details ? std::max(12, static_cast<int>(16 * scale)) : 0;
    auto button =
        [&](SDL_FRect rect, const std::string& value, bool active, int kind, int index, const std::string& icon = {})
    {
        Home::button({left + rect.x * scale, top + rect.y * scale, rect.w * scale, rect.h * scale}, value, active, kind,
                     index, icon, action_text_size);
    };
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    box({0, 0, layout.width, layout.height}, {0, 0, 0, 180});
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    box({left, top, dialog_width, dh * scale}, {32, 32, 32, 255});
    line(padding, title, title_size, ink, (details_game || editor) ? cover_text_width : inner);
    float message_y = body_top;
    for (const auto& [value, size, color] : message)
    {
        line(message_y, value, size, color);
        message_y += font_size(size) / scale + spacing;
    }

    if (details_game || editor)
    {
        const SDL_FRect cover{left + (dw - padding - cover_size) * scale, top + padding * scale,
                              cover_size * scale, cover_size * scale};
        if (!boxart.draw(editor ? draft.save_id : details_game->save_id, cover, editor))
        {
            text.icon(cover.x, cover.y, cover.w, "placeholder");
        }
    }

    if (modal == Modal::Browse)
    {
        const auto& folder = browser.current_folder();
        const auto& entries = browser.items();
        const float rows_top = body_top + ((purpose == BrowsePurpose::BoxArt) ? 2 : 1) * body_stride;
        line(body_top, folder.string(), 13, muted);
        if (purpose == BrowsePurpose::BoxArt)
        {
            line(body_top + body_stride, "PNG, JPEG, or BMP. The image is copied when you save changes.", 13, muted);
        }
        if (browser.loading())
        {
            line(rows_top + spacing, (purpose == BrowsePurpose::Archive) ? "Reading ZIP..." : "Reading folder...", 16, muted);
        }
        else if (entries.empty())
        {
            line(rows_top + spacing, (purpose == BrowsePurpose::Archive) ? "No compatible ROM files found." : "This folder is empty.",
                 16, muted);
        }
        const int browser_rows = std::max(1, static_cast<int>((dh - rows_top - padding + spacing) / action_stride));
        browser.scroll_into_view(browser_rows);
        for (int i = browser.top(); i < static_cast<int>(entries.size()) && i < browser.top() + browser_rows; ++i)
        {
            const auto& entry = entries[i];
            const bool parent = entry.directory && entry.path == folder.parent_path();
            auto name = (purpose == BrowsePurpose::Archive) ? entry.path.generic_string()
                        : parent                            ? ".. (parent folder)"
                                                            : entry.path.filename().string();
            button({padding, rows_top + (i - browser.top()) * action_stride, inner, action_height}, name, i == browser.selected(), 4, i,
                   entry.directory ? (parent ? "folder_open" : "folder") : "");
        }
        return;
    }
    if (details_game)
    {
        int sys = system_index(details_game->system);
        line(body_top,
             ((sys < 0) ? "Unknown system" : systems()[sys].name) + "  /  " +
                 fs::path(details_game->core).filename().string(),
             12, muted, cover_text_width);
        line(body_top + details_stride, "Playtime: " + format_playtime(details_game->playtime), 14, ink, cover_text_width);
        if (missing_file)
        {
            line(body_top + 2 * details_stride, "File missing. Choose Locate file below.", 14, muted, cover_text_width);
        }
    }
    if (editor)
    {
        float y = path_top;
        for (const auto& path_line : editor_path_lines)
        {
            line(y, path_line, 12, muted, cover_text_width);
            y += editor_line_step;
        }
        if (editing)
        {
            line(y, "Save folder: " + draft.save_name, 12, muted, cover_text_width);
        }
        line(guidance_y, text_field == TextField::RunnerFlags ? "Quote values that contain spaces."
                          : editing ? "Changes are applied when you save."
                          : (draft.system == "generic") ? "ROM can be skipped for cores that support running without content."
                                                        : "Choose a system and core, then confirm to save.",
             14, muted, cover_text_width);
    }
    for (int i = first_action; i < last_action; ++i)
    {
        button({padding, action_top + (i - first_action) * action_stride, inner, action_height}, rows[i],
               choice == i, 3, i);
    }
}
