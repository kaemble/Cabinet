// Exercise the actual UI event handlers and drawing against a temporary library.
#include "home_window.h"
#include "disc_playlist.h"
#include "firmware.h"
#include "save_storage.h"
#include <cmath>
#include <iostream>
#include <fstream>
#include <sstream>
#include <sqlite3.h>
#include "archive_fixture.h"
#include "firmware_fixture.h"
#include "virtual_gamepad.h"
static void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
static void key(Home& home, SDL_Scancode code, SDL_Keymod mod = SDL_KMOD_NONE) {
    SDL_Event e{}; e.type = SDL_EVENT_KEY_DOWN; e.key.scancode = code; e.key.mod = mod; home.event(e);
}
static void type(Home& home, const char* value) {
    SDL_Event e{}; e.type = SDL_EVENT_TEXT_INPUT; e.text.text = value; home.event(e);
}
static int sql_statements = 0;
static int full_library_reads = 0;
static int trace_sql(unsigned, void*, void* statement, void*) {
    ++sql_statements;
    if (std::string_view(sqlite3_sql(static_cast<sqlite3_stmt*>(statement))).find(" FROM games ORDER BY") != std::string_view::npos)
        ++full_library_reads;
    return 0;
}
static int trace_connection(sqlite3* db, char**, const sqlite3_api_routines*) {
    return sqlite3_trace_v2(db, SQLITE_TRACE_STMT, trace_sql, nullptr);
}
static int check_details_artwork(SDL_Renderer* renderer, float aspect_ratio)
{
    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> image(SDL_RenderReadPixels(renderer, nullptr), SDL_DestroySurface);
    require(image != nullptr, SDL_GetError());
    auto shade = [&](int x, int y)
    {
        SDL_Color color{};
        require(SDL_ReadSurfacePixel(image.get(), x, y, &color.r, &color.g, &color.b, &color.a), SDL_GetError());
        return color.g;
    };
    auto matches = [&](int x, int y, Uint8 green)
    {
        const auto value = shade(x, y);
        return green == 220 ? std::abs(value - green) <= 8 : value == green;
    };
    const int x = image->w * 3 / 4;
    auto find_row = [&](int y, Uint8 green)
    {
        while (y < image->h && !matches(x, y, green))
        {
            ++y;
        }
        require(y < image->h, "Details artwork or background did not render");
        return y;
    };
    const int dialog_top = find_row(0, 32);
    const int art_top = find_row(dialog_top, 220);
    const int art_bottom = find_row(art_top, 32);
    const int action_top = find_row(art_bottom, 38);
    auto row_width = [&](int y, Uint8 green)
    {
        int left = x, right = x;
        while (left > 0 && matches(left - 1, y, green))
        {
            --left;
        }
        while (right < image->w && matches(right, y, green))
        {
            ++right;
        }
        return std::pair{right - left, right};
    };
    const auto [dialog_width, dialog_right] = row_width(dialog_top, 32);
    const auto [art_width, art_right] = row_width(art_top, 220);
    const int art_height = art_bottom - art_top;
    const float slot_size = dialog_width / 3.0f;
    const float padding = (action_top - dialog_top - slot_size) / 2;
    require(std::abs(std::max(art_width, art_height) - slot_size) <= 2,
            "Artwork must fit the square slot occupying one third of the details dialog width");
    require(std::abs(art_height - aspect_ratio * art_width) <= 2, "Details artwork changed aspect ratio");
    require(std::abs(art_top - dialog_top - padding - (slot_size - art_height) / 2) <= 2 &&
                std::abs(dialog_right - art_right - padding - (slot_size - art_width) / 2) <= 2,
            "Artwork must be centered in its square slot");
    const int gutter_x = dialog_right - dialog_width + 1;
    int dialog_bottom = dialog_top;
    while (dialog_bottom < image->h && shade(gutter_x, dialog_bottom) == 32)
    {
        ++dialog_bottom;
    }
    require(dialog_bottom > action_top, "Details dialog gutter ended before the actions");
    return dialog_bottom - dialog_top;
}

static int check_dialog_size(SDL_Renderer* renderer, int max_height = 0)
{
    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> image(SDL_RenderReadPixels(renderer, nullptr), SDL_DestroySurface);
    require(image != nullptr, SDL_GetError());
    auto shade = [&](int x, int y)
    {
        SDL_Color color{};
        require(SDL_ReadSurfacePixel(image.get(), x, y, &color.r, &color.g, &color.b, &color.a), SDL_GetError());
        return color.r == color.g && color.g == color.b ? color.g : -1;
    };
    const int x = image->w / 2;
    int top = 0, bottom = image->h - 1;
    while (top < bottom && shade(x, top) != 32)
    {
        ++top;
    }
    while (bottom > top && shade(x, bottom) != 32)
    {
        --bottom;
    }
    int right = x;
    while (right < image->w && shade(right, top) == 32)
    {
        ++right;
    }
    require(std::abs(2 * (right - x) - image->w * 0.75f) <= 2, "Dialogs must use the shared width");
    if (max_height == 0)
    {
        return bottom - top + 1;
    }
    int last_button = bottom;
    while (last_button > top && shade(x, last_button) == 32)
    {
        --last_button;
    }
    require(shade(x, last_button) == 38 && bottom - last_button <= 28,
            "The dialog must end just after its last button");
    require(bottom - top + 1 <= max_height, "The dialog must fit vertically without excess space");
    return bottom - top + 1;
}

static void check_multi_disc(SDL_Window* window, SDL_Renderer* renderer, const fs::path& profile,
                             const char* core, const char* runner, bool from_playlist)
{
    const auto content = profile / "content";
    const auto first = content / "A Disc.iso";
    const auto extra_folder = from_playlist ? content / "Discs" : content;
    const auto second = extra_folder / "B Disc.iso";
    const auto third = extra_folder / "C Disc.iso";
    const auto playlist = content / "Imported.M3U";
    const auto primary = from_playlist ? playlist : first;
    const std::string playlist_text = "\xef\xbb\xbf#EXTM3U\r\n\"A Disc.iso\"\r\n#EXTINF:0,Disc Two\r\nDiscs/B Disc.iso\r\n";
    fs::create_directories(extra_folder);
    std::ofstream(first) << "first disc";
    std::ofstream(second) << "second disc";
    if (from_playlist)
    {
        std::ofstream(third) << "third disc";
        std::ofstream(playlist, std::ios::binary) << playlist_text;
    }
    {
        Home home(window, renderer, profile, runner);
        home.select_system("gc");
        home.import_file(primary);
        for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
        key(home, SDL_SCANCODE_RETURN);
    }
    Library library(profile / "library.sqlite3");
    require(library.games().size() == 1, "Disc content did not import as one game");
    auto game = library.games().front();
    game.core = core;
    game.runner_flags = "--no-audio --windowed --paused";
    library.update(game);
    const auto expected = from_playlist ? std::vector<fs::path>{third} : std::vector<fs::path>{second, first};
    for (bool augmented : {false, true})
    {
        std::ostringstream log;
        Home home(window, renderer, profile, runner, {HomeLogLevel::Debug, &log});
        auto wait_for = [&](std::string_view message)
        {
            const auto deadline = SDL_GetTicks() + 5000;
            do
            {
                home.tick();
                if (log.str().find(message) != std::string::npos)
                {
                    return true;
                }
                SDL_Delay(1);
            } while (SDL_GetTicks() < deadline);
            return false;
        };
        home.select_system("gc");
        key(home, SDL_SCANCODE_RIGHT);
        key(home, SDL_SCANCODE_RETURN);
        key(home, SDL_SCANCODE_RETURN);
        require(wait_for("reported the game ready"), "Disc fixture did not launch");
        const auto diagnostics = log.str();
        const std::string marker = "Launching cabinet-runner: ";
        const auto begin = diagnostics.find(marker) + marker.size();
        const auto args = parse_runner_flags(diagnostics.substr(begin, diagnostics.find('\n', begin) - begin));
        const auto rom_arg = std::ranges::find(args, "--rom");
        require(rom_arg != args.end() && rom_arg + 1 != args.end(), "Runner launch omitted the disc content");
        const fs::path launched = *(rom_arg + 1);
        const bool enable_swap = augmented ? expected.size() > 1 : from_playlist;
        require((std::ranges::find(args, "--multi-disc") != args.end()) == enable_swap,
                "Home enabled disc swapping for the wrong number of discs");
        if (augmented)
        {
            require(launched != primary && launched.stem() == primary.stem() &&
                        disc_playlist::files(launched) == expected,
                    "Temporary playlist lost the disc order or original content basename");
        }
        else
        {
            require(launched == primary, "An unedited game should launch its imported content");
        }
        key(home, SDL_SCANCODE_RETURN);
        key(home, SDL_SCANCODE_DOWN);
        key(home, SDL_SCANCODE_RETURN);
        require(wait_for("exited with status 0"), "Disc fixture runner did not stop");
        if (augmented)
        {
            require(!fs::exists(launched), "Temporary playlist survived the runner");
            continue;
        }
        key(home, SDL_SCANCODE_DOWN);
        key(home, SDL_SCANCODE_RETURN);
        for (int i = 0; i < 6; ++i) key(home, SDL_SCANCODE_DOWN);
        key(home, SDL_SCANCODE_RETURN);
        home.draw();
        check_dialog_size(renderer);
        key(home, SDL_SCANCODE_RETURN);
        for (int i = 0; i < 100; ++i)
        {
            home.tick();
            SDL_Delay(1);
        }
        key(home, SDL_SCANCODE_DOWN);
        key(home, SDL_SCANCODE_DOWN);
        key(home, SDL_SCANCODE_RETURN);
        if (from_playlist)
        {
            SDL_VirtualJoystickDesc desc{};
            SDL_INIT_INTERFACE(&desc);
            identify_virtual_gamepad(desc);
            desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
            desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
            desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
            const auto controller = SDL_AttachVirtualJoystick(&desc);
            require(controller != 0, SDL_GetError());
            auto* joystick = SDL_OpenJoystick(controller);
            require(joystick, SDL_GetError());
            SDL_Event attached{};
            attached.type = SDL_EVENT_GAMEPAD_ADDED;
            attached.gdevice.which = controller;
            home.event(attached);
            home.controller_input(true);
            const auto press = [&](SDL_GamepadButton button)
            {
                require(SDL_SetJoystickVirtualButton(joystick, button, true), SDL_GetError());
                SDL_UpdateJoysticks();
                SDL_UpdateGamepads();
                home.controller_input(true);
                require(SDL_SetJoystickVirtualButton(joystick, button, false), SDL_GetError());
                SDL_UpdateJoysticks();
                SDL_UpdateGamepads();
                home.controller_input(true);
            };
            press(SDL_GAMEPAD_BUTTON_WEST);
            press(SDL_GAMEPAD_BUTTON_DPAD_UP);
            press(SDL_GAMEPAD_BUTTON_DPAD_UP);
            press(SDL_GAMEPAD_BUTTON_SOUTH);
            press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
            press(SDL_GAMEPAD_BUTTON_NORTH);
            press(SDL_GAMEPAD_BUTTON_NORTH);
            press(SDL_GAMEPAD_BUTTON_NORTH);
            SDL_CloseJoystick(joystick);
            require(SDL_DetachVirtualJoystick(controller), SDL_GetError());
        }
        else
        {
            key(home, SDL_SCANCODE_M);
            key(home, SDL_SCANCODE_UP);
            key(home, SDL_SCANCODE_M);
            key(home, SDL_SCANCODE_M);
            key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_ESCAPE);
        }
        require(library.game(game.id)->disc_order.empty(), "Disc changes escaped the Details draft");
        key(home, SDL_SCANCODE_ESCAPE);
        key(home, SDL_SCANCODE_DOWN);
        key(home, SDL_SCANCODE_RETURN);
        require(library.game(game.id)->disc_order == expected, "Details did not save the edited disc order");
    }
    const auto current = library.game(game.id);
    require(current && current->path == primary && current->save_id == game.save_id && current->save_name == game.save_name,
            "Adding discs changed the original path or save identity");
    require(fs::exists(first) && fs::exists(second), "Removing discs deleted original media");
    if (from_playlist)
    {
        std::ifstream input(playlist, std::ios::binary);
        const std::string contents((std::istreambuf_iterator<char>(input)), {});
        require(contents == playlist_text, "Adding discs modified the user's playlist");
    }
}

int main(int argc, char** argv) {
    try {
        require(argc == 4, "Expected scratch directory, test core, and runner");
        fs::path dir = fs::path(argv[1]) / ("home-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        require(SDL_setenv_unsafe("HOME", dir.c_str(), 1) == 0, "Could not isolate the ROM cache");
        auto rom = dir / "A test game.gbc";
        std::ofstream(rom) << "metadata test only";
        isolate_virtual_gamepads();
        require(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD), SDL_GetError());
        auto* window = SDL_CreateWindow("Home test", 1200, 800, 0);
        require(window != nullptr, SDL_GetError());
        auto* renderer = SDL_CreateRenderer(window, nullptr);
        require(renderer != nullptr, SDL_GetError());
        {
            Home home(window, renderer, dir, "/unused");
            home.draw();
            bool rejected = false;
            try { home.import_file(rom); } catch (const std::exception&) { rejected = true; }
            require(rejected, "Import allowed without selecting a system");
            home.select_system("gb");
            home.import_file(rom);
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            Library inspect(dir / "library.sqlite3");
            require(inspect.games().size() == 1, "Confirm import must persist a game");
            require(inspect.games()[0].system == "gb" && !inspect.games()[0].core.empty(), "Import must record reviewed system/core");
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(inspect.games()[0].favorite, "Favorite action must persist");
            key(home, SDL_SCANCODE_UP); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_RETURN); key(home, SDL_SCANCODE_A, SDL_KMOD_CTRL);
            type(home, "Renamed game"); key(home, SDL_SCANCODE_RETURN);
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            const char* flags = R"(--timing-stats --system-dir "/custom system")";
            type(home, R"(--system-dir "unclosed)"); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN);
            rejected = false;
            try { key(home, SDL_SCANCODE_RETURN); } catch (const std::exception&) { rejected = true; }
            require(rejected && inspect.games()[0].runner_flags.empty(), "An incomplete quote must keep edits unsaved");
            key(home, SDL_SCANCODE_UP); key(home, SDL_SCANCODE_UP); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_A, SDL_KMOD_CTRL); type(home, flags); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(inspect.games()[0].title == "Renamed game", "Edit details must save new title");
            require(inspect.games()[0].runner_flags == flags, "Edit details must save the game's extra runner flags");
            home.draw();
            auto* screen = SDL_RenderReadPixels(renderer, nullptr);
            require(screen != nullptr, SDL_GetError());
            require(SDL_SaveBMP(screen, (dir / "details.bmp").string().c_str()), SDL_GetError());
            SDL_DestroySurface(screen);
            key(home, SDL_SCANCODE_ESCAPE); home.draw();
            screen = SDL_RenderReadPixels(renderer, nullptr);
            require(screen != nullptr, SDL_GetError());
            require(SDL_SaveBMP(screen, (dir / "library.bmp").string().c_str()), SDL_GetError());
            SDL_DestroySurface(screen);
            SDL_SetWindowSize(window, 900, 600);
            home.draw();
            screen = SDL_RenderReadPixels(renderer, nullptr);
            require(screen != nullptr, SDL_GetError());
            require(SDL_SaveBMP(screen, (dir / "library-small.bmp").string().c_str()), SDL_GetError());
            SDL_DestroySurface(screen);
            home.select_system("gb");
            home.import_file(rom);
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            require(inspect.games().size() == 1 && inspect.games()[0].title == "Renamed game" &&
                    inspect.games()[0].runner_flags == flags, "Duplicate import must preserve existing metadata");
            // Controller-only navigation from the library to a persisted action.
            key(home, SDL_SCANCODE_ESCAPE);
            SDL_VirtualJoystickDesc desc{}; SDL_INIT_INTERFACE(&desc);
            identify_virtual_gamepad(desc);
            desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
            desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT; desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
            desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
            desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
            auto id = SDL_AttachVirtualJoystick(&desc);
            require(id != 0, SDL_GetError());
            auto* joystick = SDL_OpenJoystick(id);
            require(joystick != nullptr, SDL_GetError());
            SDL_Event added{}; added.type = SDL_EVENT_GAMEPAD_ADDED; added.gdevice.which = id; home.event(added);
            home.controller_input(true);
            auto press = [&](SDL_GamepadButton b) {
                require(SDL_SetJoystickVirtualButton(joystick, b, true), SDL_GetError());
                SDL_UpdateJoysticks(); SDL_UpdateGamepads(); home.controller_input(true);
                require(SDL_SetJoystickVirtualButton(joystick, b, false), SDL_GetError());
                SDL_UpdateJoysticks(); SDL_UpdateGamepads(); home.controller_input(true);
            };
            auto tilt = [&](int value) {
                require(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFTY, value), SDL_GetError());
                SDL_UpdateJoysticks(); SDL_UpdateGamepads();
            };
            for (int direction : {-24000, 24000}) {
                tilt(direction); home.controller_input(true);
                SDL_Event focus{}; focus.type = SDL_EVENT_WINDOW_FOCUS_LOST; home.event(focus);
                home.controller_input(false);
                // A release received while unfocused must not leave repeat armed.
                tilt(0);
                focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED; home.event(focus);
                home.needs_redraw = false;
                home.controller_input(true); home.controller_input(true);
                require(!home.needs_redraw, "Stick released in background restarted menu navigation on focus return");
                // Model a backend that still reports the pre-focus-loss tilt.
                tilt(direction);
                focus.type = SDL_EVENT_WINDOW_FOCUS_LOST; home.event(focus);
                focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED; home.event(focus);
                home.needs_redraw = false;
                for (int i = 0; i < 3; ++i) home.controller_input(true);
                require(!home.needs_redraw, "Stale stick state rearmed repeat without returning to neutral");
                tilt(0); home.controller_input(true);
                tilt(direction); home.controller_input(true);
                require(home.needs_redraw, "Fresh stick movement was ignored after returning to neutral");
                tilt(0); home.controller_input(true);
            }
            // The navigation checks may have changed sidebar/focus. Return to
            // the game card before continuing the existing details flow.
            home.select_system("gb"); home.draw();
            SDL_Event card{}; card.type = SDL_EVENT_MOUSE_BUTTON_DOWN; card.button.button = SDL_BUTTON_LEFT;
            card.button.x = home.layout.left + home.layout.gap;
            card.button.y = home.layout.grid_top + home.layout.gap;
            home.event(card); key(home, SDL_SCANCODE_ESCAPE);
            press(SDL_GAMEPAD_BUTTON_SOUTH); // Open selected game's details.
            press(SDL_GAMEPAD_BUTTON_DPAD_DOWN); press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
            press(SDL_GAMEPAD_BUTTON_SOUTH);
            require(!inspect.games()[0].favorite, "Controller must navigate details and toggle favorite");
            // Returning focus with confirm held must not activate a second action.
            home.controller_input(false);
            SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, true);
            SDL_UpdateJoysticks(); SDL_UpdateGamepads(); home.controller_input(true);
            require(!inspect.games()[0].favorite, "Held controller button must not activate on focus return");
            SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, false);
            SDL_UpdateJoysticks(); SDL_UpdateGamepads(); home.controller_input(true);
            press(SDL_GAMEPAD_BUTTON_EAST); // Return to library.
            require(SDL_DetachVirtualJoystick(id), SDL_GetError());
            SDL_Event removed{}; removed.type = SDL_EVENT_GAMEPAD_REMOVED; removed.gdevice.which = id; home.event(removed);
            SDL_CloseJoystick(joystick);
            key(home, SDL_SCANCODE_RETURN); // Reopen details, initial choice is Play.
            for (int i = 0; i < 3; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN); key(home, SDL_SCANCODE_RETURN);
            require(inspect.games().size() == 1, "Cancel must keep library entry");
            for (int i = 0; i < 3; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(inspect.games().empty() && fs::exists(rom), "Confirmed remove must keep original file");
            home.draw();
            // Jump past both A titles to the first B title.
            std::ofstream(dir / "another.gbc") << "metadata test only";
            std::ofstream(dir / "Beta.gbc") << "metadata test only";
            key(home, SDL_SCANCODE_I);
            for (int i = 0; i < 100; ++i) { home.tick(); SDL_Delay(1); }
            key(home, SDL_SCANCODE_DOWN); // Parent folder is first; fixture ROM sorts next.
            key(home, SDL_SCANCODE_RIGHT);
            key(home, SDL_SCANCODE_RETURN);
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            require(inspect.games().size() == 1 && inspect.games()[0].title == "Beta",
                    "File browser must jump past all titles with the same letter");
        }
        {
            const auto profile = dir / "launch";
            fs::create_directories(profile);
            Library seed(profile / "library.sqlite3");
            Game fixture{0, rom.string(), "Launch fixture", "gb", argv[2]};
            fixture.runner_flags = "--windowed --no-audio --paused";
            seed.add(fixture);
            std::ostringstream log;
            Home home(window, renderer, profile, argv[3], {HomeLogLevel::Debug, &log});
            home.select_system("gb");
            key(home, SDL_SCANCODE_RIGHT);
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_RETURN);
            home.draw();
            check_dialog_size(renderer);
            auto wait_for_log = [&](std::string_view message, Uint64 timeout)
            {
                const auto deadline = SDL_GetTicks() + timeout;
                do
                {
                    home.tick();
                    if (log.str().find(message) != std::string::npos)
                    {
                        return true;
                    }
                    SDL_Delay(1);
                } while (SDL_GetTicks() < deadline);
                return false;
            };
            require(SDL_HideWindow(window), SDL_GetError());
            require(!home.can_release_renderer(), "Home must keep its renderer until the runner reports readiness");
            require(wait_for_log("reported the game ready", 5000), "The runner did not start");
            require(home.can_release_renderer(), "Home must release rendering resources while hidden during play");
            home.set_renderer(nullptr);
            SDL_DestroyRenderer(renderer);
            require(!wait_for_log("exited with status", 100), "Releasing the renderer interrupted the runner");
            require(SDL_ShowWindow(window), SDL_GetError());
            renderer = SDL_CreateRenderer(window, nullptr);
            require(renderer != nullptr, SDL_GetError());
            home.set_renderer(renderer);
            home.draw();
            check_dialog_size(renderer);
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_RETURN);
            require(!wait_for_log("exited with status", 100), "Cancelling Stop must leave the runner active");
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            require(wait_for_log("exited with status", 5000), "Confirming Stop must terminate the runner");
            require(log.str().find("exited with status 0\n") != std::string::npos,
                    "Confirming Stop must let the runner shut down cleanly");
            home.draw();
            check_dialog_size(renderer);
        }
        check_multi_disc(window, renderer, dir / "multi-disc-image", argv[2], argv[3], false);
        check_multi_disc(window, renderer, dir / "multi-disc-playlist", argv[2], argv[3], true);
        {
            const auto profile = dir / "relocation", content = profile / "content";
            fs::create_directories(content);
            const auto extracted = content / "A.gbc", multiple = content / "B.zip", single = content / "C.zip";
            const auto missing = content / "Missing.gbc";
            std::ofstream(extracted) << "ROM fixture";
            std::ofstream(missing) << "Original ROM fixture";
            write_zip(multiple, {{"nested/First.gbc", "first"}, {"Other.gba", "other system"}, {"Second.gbc", "second"}});
            write_zip(single, {{"renamed/Only.gbc", "only"}});
            Library inspect(profile / "library.sqlite3");
            Game original{0, missing.string(), "Original title", "gb", argv[2], true};
            const auto id = inspect.add(original).id;
            original = *inspect.game(id);
            fs::remove(missing);
            save_storage::write(profile / "browser.conf", {{"rom", content.string()}});
            Home home(window, renderer, profile, "/unused");
            home.select_system("gb");
            key(home, SDL_SCANCODE_RIGHT);
            key(home, SDL_SCANCODE_RETURN);
            auto settle = [&]
            {
                for (int i = 0; i < 100; ++i)
                {
                    home.tick();
                    SDL_Delay(1);
                }
            };
            auto locate = [&](int index)
            {
                key(home, SDL_SCANCODE_RETURN);
                settle();
                for (int i = 0; i < index; ++i) key(home, SDL_SCANCODE_DOWN);
                key(home, SDL_SCANCODE_RETURN);
                settle();
            };
            auto edit_locate = [&]
            {
                key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
                for (int i = 0; i < 3; ++i) key(home, SDL_SCANCODE_UP);
            };
            locate(2);
            require(inspect.game(id)->path == missing, "Opening a ZIP picker changed the library");
            key(home, SDL_SCANCODE_ESCAPE);
            require(inspect.game(id)->archive_member.empty(), "Cancelling relocation changed the selected ROM");
            locate(2);
            key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            require(inspect.game(id)->path == missing, "ZIP relink committed before the background check completed");
            key(home, SDL_SCANCODE_ESCAPE);
            settle();
            require(inspect.game(id)->path == missing, "Cancelled ZIP check committed a relink");
            key(home, SDL_SCANCODE_RETURN);
            settle();
            auto saved = *inspect.game(id);
            require(saved.path == multiple && saved.archive_member == "Second.gbc",
                    "The primary action for a missing game did not save the replacement ZIP member");
            const auto cached = rom_cache::prepare(saved).path;
            require(fs::is_regular_file(cached), "ROM fixture did not enter the cache");
            edit_locate();
            locate(3);
            require(inspect.game(id)->path == multiple && fs::is_regular_file(cached),
                    "Locating a ROM in Edit details changed an unconfirmed entry");
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            settle();
            saved = *inspect.game(id);
            require(saved.path == single && saved.archive_member == "renamed/Only.gbc",
                    "Relocating to a single-member ZIP did not select its renamed ROM automatically");
            require(!fs::exists(cached), "Relinking the ZIP did not invalidate the cached ROM");
            edit_locate();
            locate(1);
            locate(2);
            key(home, SDL_SCANCODE_ESCAPE);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            saved = *inspect.game(id);
            require(saved.path == extracted && saved.archive_member.empty(), "Relocating to an extracted ROM retained the ZIP member");
            require(saved.id == original.id && saved.save_id == original.save_id && saved.save_name == original.save_name &&
                        saved.title == original.title && saved.core == original.core && saved.favorite == original.favorite,
                    "ROM relocation changed game metadata or save identity");
            require(fs::exists(extracted) && fs::exists(multiple) && fs::exists(single), "Relocation changed original files");
        }
        {
            auto responsive_dir = dir / "responsive";
            fs::create_directories(responsive_dir);
            Library seed(responsive_dir / "library.sqlite3");
            for (int i = 0; i < 18; ++i) {
                std::string title = "Game " + std::string(i < 10 ? "0" : "") + std::to_string(i);
                auto path = responsive_dir / (title + ".gbc");
                std::ofstream(path) << "layout test fixture";
                seed.add({0, path.string(), title, "gb", "test-core"});
            }
            BoxArt art(renderer, responsive_dir);
            const auto fixture = responsive_dir / "details-cover.png";
            const auto games = seed.games();
            for (auto [index, height] : {std::pair{4, 24}, std::pair{5, 48}})
            {
                auto* cover = SDL_CreateSurface(32, height, SDL_PIXELFORMAT_RGBA32);
                require(cover, SDL_GetError());
                require(SDL_FillSurfaceRect(cover, nullptr, SDL_MapSurfaceRGBA(cover, 0, 220, 0, 255)), SDL_GetError());
                require(SDL_SavePNG(cover, fixture.c_str()), SDL_GetError());
                SDL_DestroySurface(cover);
                art.select(fixture);
                art.save(games[index].save_id);
            }
            Home home(window, renderer, responsive_dir, "/unused");
            for (auto size : {std::pair{1920, 1080}, std::pair{1440, 900}, std::pair{600, 1000}, std::pair{560, 600}, std::pair{1000, 700}}) {
                require(SDL_SetWindowSize(window, size.first, size.second), SDL_GetError());
                home.draw();
                int w, h; SDL_RendererLogicalPresentation mode;
                SDL_GetRenderLogicalPresentation(renderer, &w, &h, &mode);
                require(w == size.first && h == size.second && mode == SDL_LOGICAL_PRESENTATION_STRETCH,
                    "Home layout must use the actual window aspect ratio");
                require(home.layout.side == size.first * .20f, "Sidebar must occupy 20 percent of the viewport");
                require(home.layout.grid_top + home.layout.grid_rows * (home.layout.card_height + home.layout.gap)
                            <= size.second - home.layout.bar_height + 1,
                        "Game grid must stay above the bottom bar");
                require(home.layout.columns == (size.first == 1920 ? 5 : size.first == 1440 ? 4 : size.first <= 600 ? 1 : 3),
                    "Grid must change column count with available width");
                if (size.first == 600) {
                    require(home.layout.card_height > home.layout.card_width,
                            "Grid cards must reserve space below the square artwork area");
                    auto* image = SDL_RenderReadPixels(renderer, nullptr);
                    require(image != nullptr, SDL_GetError());
                    SDL_SaveBMP(image, (dir / "portrait.bmp").string().c_str()); SDL_DestroySurface(image);
                }
            }
            SDL_SetWindowSize(window, 1440, 900); home.draw();
            key(home, SDL_SCANCODE_RIGHT); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(seed.games()[4].favorite, "Grid navigation must advance by the current column count");
            require(SDL_SetWindowSize(window, 600, 1000), SDL_GetError());
            home.draw();
            const int landscape_height = check_details_artwork(renderer, .75f);
            key(home, SDL_SCANCODE_ESCAPE);
            home.draw();
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(seed.games()[5].favorite, "Portrait navigation must advance one game per row after resizing");
            home.draw();
            require(check_details_artwork(renderer, 1.5f) == landscape_height,
                    "The game dialog must have the same height for portrait and landscape artwork");
            auto* image = SDL_RenderReadPixels(renderer, nullptr);
            require(image != nullptr, SDL_GetError());
            SDL_SaveBMP(image, (dir / "portrait-details.bmp").string().c_str()); SDL_DestroySurface(image);
            require(SDL_SetWindowSize(window, 560, 600), SDL_GetError());
            home.draw();
            check_dialog_size(renderer);
            require(check_details_artwork(renderer, 1.5f) <= 600 - home.layout.bar_height,
                    "Details must fit above the bottom bar after resizing");
            require(SDL_SetWindowSize(window, 600, 1000), SDL_GetError());
            key(home, SDL_SCANCODE_ESCAPE); home.draw();
            SDL_Event click{}; click.type = SDL_EVENT_MOUSE_BUTTON_DOWN; click.button.button = SDL_BUTTON_LEFT;
            click.button.x = home.layout.left + home.layout.content - 30; click.button.y = home.layout.gap * 2 + home.layout.header_height + home.layout.toolbar_height / 2;
            home.event(click); home.draw(); // Switch the portrait view to list via its resized hit target.
            const SDL_Rect sample{static_cast<int>(home.layout.left + home.layout.content - 5),
                                  static_cast<int>(home.layout.height - home.layout.bar_height - 5), 1, 1};
            auto* partial_row = SDL_RenderReadPixels(renderer, &sample);
            require(partial_row != nullptr, SDL_GetError());
            SDL_Color color{};
            require(SDL_ReadSurfacePixel(partial_row, 0, 0, &color.r, &color.g, &color.b, &color.a), SDL_GetError());
            SDL_DestroySurface(partial_row);
            require(color.r == 38 && color.g == 38 && color.b == 38,
                    "The partially visible list row must render above the bottom bar");
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(seed.games()[6].favorite, "Resized list-view button and single-row navigation must work");
        }
        {
            SDL_SetWindowSize(window, 1200, 800);
            const auto profile = dir / "cached-search";
            fs::create_directories(profile);
            Library seed(profile / "library.sqlite3");
            for (const auto* title : {"Alpha", "Beta"}) {
                const auto path = profile / (std::string(title) + ".gbc");
                std::ofstream(path) << "search fixture";
                seed.add({0, path.string(), title, "gb", "test-core"});
            }
            const auto extension = reinterpret_cast<void(*)()>(trace_connection);
            require(sqlite3_auto_extension(extension) == SQLITE_OK, "Cannot trace Home's database connection");
            Home home(window, renderer, profile, "/unused");
            sqlite3_cancel_auto_extension(extension);
            const int initial_statements = sql_statements;
            const int initial_library_reads = full_library_reads;
            require(initial_statements > 0, "SQL tracing must observe the initial library load");
            require(initial_library_reads == 1, "Home startup must load the full library only once");
            key(home, SDL_SCANCODE_F);
            type(home, "b"); type(home, "e");
            key(home, SDL_SCANCODE_BACKSPACE);
            key(home, SDL_SCANCODE_A, SDL_KMOD_CTRL);
            type(home, "no matches");
            key(home, SDL_SCANCODE_A, SDL_KMOD_CTRL);
            type(home, "AlPhA");
            home.draw();
            key(home, SDL_SCANCODE_RETURN); // Finish text entry.
            home.select_system("gb");
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_UP);
            require(sql_statements == initial_statements, "Search and sidebar filtering must not query SQLite");
            key(home, SDL_SCANCODE_RIGHT); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN); // Favorite the filtered result.
            const auto games = seed.games();
            require(games[0].title == "Alpha" && games[0].favorite && !games[1].favorite,
                    "Cached case-insensitive search must select the matching game");
            key(home, SDL_SCANCODE_ESCAPE);
            const int statements_after_edit = sql_statements;
            key(home, SDL_SCANCODE_F); key(home, SDL_SCANCODE_A, SDL_KMOD_CTRL);
            key(home, SDL_SCANCODE_RETURN);
            home.draw();
            require(sql_statements == statements_after_edit, "Clearing search after a library edit must use the refreshed cache");
            // Rename Alpha past Beta, then select the first card. Cached ordering
            // must match SQLite, while selection follows the renamed game's ID.
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_RETURN); key(home, SDL_SCANCODE_A, SDL_KMOD_CTRL);
            type(home, "Zulu"); key(home, SDL_SCANCODE_RETURN);
            for (int i = 0; i < 6; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            require(seed.game(games[0].id)->title == "Zulu", "Editing must update the selected cached entry");
            key(home, SDL_SCANCODE_ESCAPE); home.draw();
            SDL_Event click{}; click.type = SDL_EVENT_MOUSE_BUTTON_DOWN; click.button.button = SDL_BUTTON_LEFT;
            click.button.x = home.layout.left + home.layout.gap;
            click.button.y = home.layout.grid_top + home.layout.gap;
            home.event(click);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(seed.game(games[1].id)->favorite, "Renaming must reorder cached entries by title");
            key(home, SDL_SCANCODE_ESCAPE);
            home.import_file(profile / "Alpha.gbc");
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(!seed.game(games[0].id)->favorite, "Duplicate import must retain metadata and select the existing cached entry");
            key(home, SDL_SCANCODE_ESCAPE);
            const auto added_path = profile / "Added.gbc";
            std::ofstream(added_path) << "new cached entry";
            home.import_file(added_path);
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            for (int i = 0; i < 3; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(seed.games().size() == 2 && fs::exists(added_path), "Removing a newly cached game must preserve its file");
            require(full_library_reads == initial_library_reads,
                    "Favorite, edit, import, duplicate import and removal must not reload the full library");
        }
        SDL_SetWindowSize(window, 1200, 800);
        for (const std::string system : {"psx", "ps2", "saturn"}) {
            const auto profile = dir / ("bios-" + system); fs::create_directories(profile);
            const auto image = profile / (system == "ps2" ? "game.iso" : "game.cue"); std::ofstream(image) << "fixture";
            Home home(window, renderer, profile, "/unused");
            home.select_system(system);
            home.import_file(image);
            key(home, SDL_SCANCODE_DOWN);
            for (int i = 0; i < 3; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN); home.draw();
            Library inspect(profile / "library.sqlite3");
            require(inspect.games().empty(), "Missing BIOS did not prompt before import");
            key(home, SDL_SCANCODE_ESCAPE); home.draw();
            require(inspect.games().empty(), "Cancelling BIOS setup imported the game");
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(inspect.games().size() == 1 && inspect.games()[0].system == system, "Skipping BIOS setup did not finish import");
            home.draw();
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN); home.draw();
            key(home, SDL_SCANCODE_ESCAPE);
            const auto invalid = profile / "fake-bios.bin";
            { std::ofstream file(invalid, std::ios::binary); std::string zeros(system == "ps2" ? 4 * 1024 * 1024 : 512 * 1024, 0); file.write(zeros.data(), zeros.size()); }
            bool rejected = false;
            try { install_bios(system, invalid, profile / "system"); } catch (const std::exception&) { rejected = true; }
            require(rejected && !has_bios(system, profile / "system"), "Random file accepted as a BIOS");
        }
        {
            const auto profile = dir / "ps2-bios-install", content = profile / "content";
            fs::create_directories(content);
            firmware_fixture::write(content / "A-bios.bin", firmware_fixture::ps2());
            const auto image = content / "B-game.iso";
            std::ofstream(image) << "PS2 game fixture";
            Home home(window, renderer, profile, "/unused");
            home.select_system("ps2");
            home.import_file(image);
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            Library inspect(profile / "library.sqlite3");
            require(inspect.games().empty(), "Missing PS2 BIOS did not prompt before import");
            auto choose_bios = [&]
            {
                key(home, SDL_SCANCODE_RETURN);
                for (int i = 0; i < 100; ++i) { home.tick(); SDL_Delay(1); }
                key(home, SDL_SCANCODE_DOWN);
                key(home, SDL_SCANCODE_RETURN);
                home.draw();
            };
            choose_bios();
            require(has_bios("ps2", profile / "system") && inspect.games().empty(),
                    "Selecting a PS2 BIOS did not install it before continuing import");
            key(home, SDL_SCANCODE_RETURN);
            require(inspect.games().size() == 1, "Continuing after PS2 BIOS setup did not import the game");
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            choose_bios();
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_ESCAPE);
            const auto next = content / "C-next.iso";
            std::ofstream(next) << "another PS2 game";
            home.import_file(next);
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            require(inspect.games().size() == 2, "An installed PS2 BIOS did not bypass setup on the next import");
        }
        {
            const auto profile = dir / "zip-ui";
            fs::create_directories(profile);
            const auto zip = profile / "single.zip";
            write_zip(zip, {{"folder/Inside.gbc", "ROM fixture"}, {"Other.gba", "different system"}, {"readme.txt", "ignored"}});
            const auto cores = profile / "cores";
            fs::create_directories(cores);
            fs::copy_file(argv[2], cores / "test-core.so");
            save_storage::write(profile / "browser.conf", {{"core", cores.string()}});
            Home home(window, renderer, profile, "/unused");
            auto finish_zip_import = [&]
            {
                for (int i = 0; i < 2; ++i) key(home, SDL_SCANCODE_DOWN);
                key(home, SDL_SCANCODE_RETURN);
                for (int i = 0; i < 100; ++i) { home.tick(); SDL_Delay(1); }
                key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
                for (int i = 0; i < 2; ++i) key(home, SDL_SCANCODE_DOWN);
                key(home, SDL_SCANCODE_RETURN);
                for (int i = 0; i < 100; ++i) { home.tick(); SDL_Delay(1); }
            };
            home.select_system("gb");
            home.import_file(zip);
            for (int i=0;i<100;++i) { home.tick(); SDL_Delay(1); }
            home.draw();
            finish_zip_import();
            Library inspect(profile / "library.sqlite3");
            require(inspect.games().size() == 1 && inspect.games()[0].title == "Inside" && inspect.games()[0].archive_member == "folder/Inside.gbc", "Single ROM ZIP did not auto-select and import");
            write_zip(profile / "multiple.zip", {{"First.gbc", "one"}, {"Second.gbc", "two"}});
            home.import_file(profile / "multiple.zip");
            for (int i=0;i<100;++i) { home.tick(); SDL_Delay(1); }
            home.draw(); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            finish_zip_import();
            require(inspect.games().size() == 2 && inspect.games()[1].archive_member == "Second.gbc", "ZIP member chooser did not retain selection");
        }
        {
            const auto profile = dir / "rom-cache";
            fs::create_directories(profile);
            const auto zip = profile / "game.zip";
            write_zip(zip, {{"folder/Game.gbc", "ROM fixture"}});
            Library library(profile / "library.sqlite3");
            Game game{0, zip.string(), "Offline game", "gb", argv[2]};
            game.archive_member = "folder/Game.gbc";
            game.runner_flags = "--frames 4 --no-audio";
            game = *library.game(library.add(game).id);
            const auto cached = rom_cache::prepare(game).path;
            const auto root = dir / ".cache/cabinet";
            const auto older = root / std::string(32, 'a') / "Older.gbc";
            const auto oldest = root / std::string(32, 'b') / "Oldest.gbc";
            for (const auto& rom : {older, oldest})
            {
                fs::create_directories(rom.parent_path());
                std::ofstream(rom).close();
                fs::resize_file(rom, 600ull * 1024 * 1024);
            }
            const auto now = fs::file_time_type::clock::now();
            fs::last_write_time(older, now - std::chrono::hours(1));
            fs::last_write_time(oldest, now - std::chrono::hours(2));
            fs::rename(zip, profile / "offline.zip");
            std::ostringstream log;
            Home home(window, renderer, profile, argv[3], {HomeLogLevel::Debug, &log});
            require(!fs::exists(oldest) && fs::is_regular_file(older) && fs::is_regular_file(cached),
                    "Home startup did not evict the least recently used ROM to reach 1 GiB");
            home.select_system("gb");
            key(home, SDL_SCANCODE_RIGHT);
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_RETURN);
            const auto deadline = SDL_GetTicks() + 5000;
            while (log.str().find("exited with status 0") == std::string::npos && SDL_GetTicks() < deadline)
            {
                home.tick();
                SDL_Delay(1);
            }
            require(log.str().find("exited with status 0") != std::string::npos,
                    "Home opened Locate file instead of playing the offline cached game");
            const auto config = dir / ".config/cabinet/home.conf";
            fs::create_directories(config.parent_path());
            std::ofstream(config) << "rom_cache_limit_mib 1junk\n";
            {
                Home invalid(window, renderer, profile, argv[3], {HomeLogLevel::Warn, &log});
                require(fs::is_regular_file(older) && log.str().find("Invalid rom_cache_limit_mib") != std::string::npos,
                        "An invalid cache limit did not fall back to 1024 MiB");
            }
            std::ofstream(config) << "rom_cache_limit_mib 1\n";
            {
                Home configured(window, renderer, profile, argv[3]);
                require(!fs::exists(older) && fs::is_regular_file(cached),
                        "Home did not apply the cache limit from the shared configuration file");
            }
        }
        // Exercise the same edit/confirm flow used after file chooser selection.
        for (const auto* filename : {"PSP test.cso", "PSP test.CSO", "PSP test.chd", "PSP God of War - Chains of Olympus (USA).cso"}) {
            const auto profile = dir / filename;
            fs::create_directories(profile);
            const auto disc = profile / filename;
            std::ofstream(disc) << "disc fixture";
            // Sparse fixture: large path-based discs must not inherit the ZIP
            // extraction limit or require reading the image during import.
            if (std::string_view(filename).starts_with("PSP God")) fs::resize_file(disc, 1314994625);
            Home home(window, renderer, profile, "/bin/false");
            Library inspect(profile / "library.sqlite3");
            home.select_system("psp"); home.import_file(disc);
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            const auto games = inspect.games();
            require(games.size() == 1 && games[0].system == "psp" && games[0].path == fs::canonical(disc).string() &&
                games[0].core == bundled_core(systems()[system_index("psp")]).string(), "PSP compressed disc import failed");
            const auto id = games[0].id;
            home.import_file(disc);
            for (int i = 0; i < 4; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            require(inspect.games().size() == 1 && inspect.games()[0].id == id, "PSP reimport did not select the existing entry");
            fs::remove(disc);
        }
        {
            const auto profile = dir / "boxart-profile";
            const auto images = dir / "boxart-images";
            fs::create_directories(images);
            const auto source = images / "Cover.PNG";
            auto* image = SDL_CreateSurface(24, 40, SDL_PIXELFORMAT_RGBA32);
            require(image, SDL_GetError());
            require(SDL_FillSurfaceRect(image, nullptr, SDL_MapSurfaceRGBA(image, 190, 30, 20, 255)), SDL_GetError());
            require(SDL_SavePNG(image, source.c_str()), SDL_GetError());
            SDL_DestroySurface(image);
            std::ofstream(images / "not-an-image.txt") << "Ignore this file";
            Library seed(profile / "library.sqlite3");
            const auto id = seed.add({0, rom.string(), "Box-art fixture", "gb", bundled_core(systems()[system_index("gb")]).string()}).id;
            const auto game = *seed.game(id);
            const auto owned = profile / "boxart" / (game.save_id + ".jxl");
            save_storage::write(profile / "browser.conf", {{"boxart", images.string()}});
            require(SDL_SetWindowSize(window, 560, 600), SDL_GetError());
            Home home(window, renderer, profile, "/unused");
            key(home, SDL_SCANCODE_ESCAPE);
            home.draw();
            check_dialog_size(renderer, 385);
            require(SDL_SetWindowSize(window, 1200, 800), SDL_GetError());
            home.draw();
            check_dialog_size(renderer, 385);
            require(SDL_SetWindowSize(window, 560, 600), SDL_GetError());
            key(home, SDL_SCANCODE_ESCAPE);
            home.select_system("gb");
            key(home, SDL_SCANCODE_RIGHT); key(home, SDL_SCANCODE_RETURN);
            for (int i = 0; i < 3; ++i)
            {
                key(home, SDL_SCANCODE_DOWN);
            }
            key(home, SDL_SCANCODE_RETURN);
            home.draw();
            check_dialog_size(renderer, 285);
            key(home, SDL_SCANCODE_ESCAPE);
            auto select_image = [&]
            {
                key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
                home.draw();
                const int editor_height = check_dialog_size(renderer);
                for (int i = 0; i < 3; ++i) key(home, SDL_SCANCODE_DOWN);
                key(home, SDL_SCANCODE_RETURN);
                home.draw();
                check_dialog_size(renderer);
                for (int i = 0; i < 100; ++i) { home.tick(); SDL_Delay(1); }
                key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
                home.draw();
                require(check_dialog_size(renderer) == editor_height,
                        "Details must keep the same height when previewing portrait artwork");
            };
            select_image();
            check_dialog_size(renderer);
            auto* preview = SDL_RenderReadPixels(renderer, nullptr);
            require(preview && SDL_SaveBMP(preview, (dir / "boxart-edit.bmp").c_str()), SDL_GetError());
            SDL_DestroySurface(preview);
            require(!fs::exists(owned), "Choosing box art saved an unconfirmed edit");
            key(home, SDL_SCANCODE_ESCAPE);
            home.draw();
            check_dialog_size(renderer, 245);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            require(!fs::exists(owned) && fs::exists(source), "Discarding box art changed stored or original files");
            select_image();
            fs::remove(source);
            for (int i = 0; i < 3; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            require(fs::is_regular_file(owned), "Saving Edit Details did not copy box art into Cabinet data");
            require(seed.game(id)->save_id == game.save_id && seed.game(id)->title == game.title,
                    "Choosing box art changed the game's identity or metadata");
            key(home, SDL_SCANCODE_ESCAPE); home.draw();
            SDL_SetWindowSize(window, 640, 480);
            key(home, SDL_SCANCODE_RETURN); key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            home.draw();
            preview = SDL_RenderReadPixels(renderer, nullptr);
            require(preview && SDL_SaveBMP(preview, (dir / "boxart-edit-small.bmp").c_str()), SDL_GetError());
            SDL_DestroySurface(preview);
            SDL_SetWindowSize(window, 1200, 800);
        }
        {
            SDL_SetWindowSize(window, 1200, 800);
            const auto profile = dir / "text-edit-profile";
            Library seed(profile / "library.sqlite3");
            const auto id = seed.add({0, rom.string(), "Alpha βeta", "gb", bundled_core(systems()[system_index("gb")]).string()}).id;
            Home home(window, renderer, profile, "/unused");
            home.select_system("gb");
            key(home, SDL_SCANCODE_RIGHT); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_DOWN); key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_HOME); type(home, "New ");
            key(home, SDL_SCANCODE_END); key(home, SDL_SCANCODE_BACKSPACE, SDL_KMOD_CTRL);
            type(home, "世界");
            key(home, SDL_SCANCODE_HOME); key(home, SDL_SCANCODE_RIGHT, SDL_KMOD_CTRL);
            key(home, SDL_SCANCODE_DELETE, SDL_KMOD_CTRL);
            home.draw();
            auto* screen = SDL_RenderReadPixels(renderer, nullptr);
            require(screen && SDL_SaveBMP(screen, (dir / "text-cursor-title.bmp").c_str()), SDL_GetError());
            SDL_DestroySurface(screen);
            key(home, SDL_SCANCODE_RETURN);
            for (int i = 0; i < 6; ++i) key(home, SDL_SCANCODE_DOWN);
            key(home, SDL_SCANCODE_RETURN);
            require(seed.game(id)->title == "New 世界", "Title cursor editing did not save the expected Unicode text");
            key(home, SDL_SCANCODE_ESCAPE);
            key(home, SDL_SCANCODE_F); type(home, "abcdef");
            for (int i = 0; i < 3; ++i) key(home, SDL_SCANCODE_LEFT);
            type(home, "X");
            auto copied = [&]
            {
                key(home, SDL_SCANCODE_A, SDL_KMOD_CTRL);
                key(home, SDL_SCANCODE_C, SDL_KMOD_CTRL);
                auto* value = SDL_GetClipboardText();
                require(value, SDL_GetError());
                const std::string result(value);
                SDL_free(value);
                return result;
            };
            require(copied() == "abcXdef", "Search did not insert at its cursor");
            key(home, SDL_SCANCODE_HOME);
            home.draw();
            TextRenderer measure(renderer);
            const float left = home.layout.left + home.layout.gap;
            const float y = home.layout.gap * 2 + home.layout.header_height + home.layout.toolbar_height / 2;
            auto click = [&](float x)
            {
                SDL_Event event{};
                event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
                event.button.button = SDL_BUTTON_LEFT;
                event.button.x = x; event.button.y = y;
                home.event(event);
            };
            click(left + measure.width("abcX", home.layout.body));
            type(home, "!");
            require(copied() == "abcX!def", "Mouse click did not position the search cursor");
            key(home, SDL_SCANCODE_HOME);
            home.draw();
            click(left);
            SDL_Event motion{}; motion.type = SDL_EVENT_MOUSE_MOTION;
            motion.motion.x = left + measure.width("abc", home.layout.body); motion.motion.y = y;
            home.event(motion);
            SDL_Event release{}; release.type = SDL_EVENT_MOUSE_BUTTON_UP; release.button.button = SDL_BUTTON_LEFT;
            home.event(release);
            key(home, SDL_SCANCODE_X, SDL_KMOD_CTRL);
            require(copied() == "X!def", "Dragging did not select text for cutting");
            const std::string long_query(200, 'x');
            type(home, long_query.c_str());
            key(home, SDL_SCANCODE_END);
            home.draw();
            key(home, SDL_SCANCODE_HOME);
            home.draw();
            click(left); home.event(release);
            type(home, "start");
            require(copied() == "start" + long_query, "Long-field scrolling did not track the cursor");
            key(home, SDL_SCANCODE_END);
            for (int i = 0; i < 5; ++i) key(home, SDL_SCANCODE_LEFT, SDL_KMOD_SHIFT);
            home.draw();
            screen = SDL_RenderReadPixels(renderer, nullptr);
            require(screen, SDL_GetError());
            bool highlighted = false;
            const int right = static_cast<int>(home.layout.width - home.layout.gap * 3 - home.layout.toolbar_height);
            for (int x = right - 80; x < right - 5; ++x)
            {
                SDL_Color color{};
                require(SDL_ReadSurfacePixel(screen, x, static_cast<int>(y),
                                             &color.r, &color.g, &color.b, &color.a), SDL_GetError());
                highlighted = highlighted || (color.r == Home::accent.r && color.g == Home::accent.g && color.b == Home::accent.b);
            }
            require(highlighted, "A short selection at the end of a long field must remain visible");
            require(screen && SDL_SaveBMP(screen, (dir / "text-cursor-search.bmp").c_str()), SDL_GetError());
            SDL_DestroySurface(screen);
        }
        SDL_DestroyRenderer(renderer); SDL_DestroyWindow(window); SDL_Quit();
        std::cout << "Home import, edit, favorite, duplicate, and removal UI checks passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; SDL_Quit(); return 1; }
}
