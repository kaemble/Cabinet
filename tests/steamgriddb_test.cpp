#include "home_window.h"
#include "save_storage.h"
#include <iostream>
#include "test_support.h"
#include <atomic>
#include <cmath>
#include <fstream>

static void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

static void key(Home& home, SDL_Scancode code)
{
    SDL_Event event{};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.scancode = code;
    home.event(event);
}

static void down(Home& home, int count)
{
    for (int i = 0; i < count; ++i)
    {
        key(home, SDL_SCANCODE_DOWN);
    }
}

static void settle(Home& home)
{
    for (int i = 0; i < 100; ++i)
    {
        home.tick();
        SDL_Delay(1);
    }
}

static std::pair<int, int> check_editor_preview(SDL_Renderer* renderer)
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
    int x = image->w * 5 / 6;
    auto find_row = [&](int y, Uint8 green)
    {
        while (y < image->h && !matches(x, y, green))
        {
            ++y;
        }
        require(y < image->h, "Editor preview or background did not render");
        return y;
    };
    auto right_edge = [&](int y, Uint8 green)
    {
        int right = x;
        while (right < image->w && matches(right, y, green))
        {
            ++right;
        }
        return right;
    };
    const int panel_top = find_row(0, 32);
    const int panel_right = right_edge(panel_top, 32);
    int preview_top = panel_top;
    for (; preview_top < image->h; ++preview_top)
    {
        for (x = image->w / 2; x < panel_right && !matches(x, preview_top, 220); ++x)
        {
        }
        if (x < panel_right)
        {
            break;
        }
    }
    require(preview_top < image->h, "Editor preview did not render");
    const int preview_bottom = find_row(preview_top, 32);
    int preview_left = x;
    while (preview_left > 0 && matches(preview_left - 1, preview_top, 220))
    {
        --preview_left;
    }
    const int preview_right = right_edge(preview_top, 220);
    const int top_padding = preview_top - panel_top;
    const int right_padding = panel_right - preview_right;
    int action_top = preview_bottom;
    while (action_top < image->h && shade(x, action_top) == 32)
    {
        ++action_top;
    }
    require(action_top < image->h && (shade(x, action_top) == 38 || shade(x, action_top) == 147),
            "The first editor button must follow the preview");
    const int bottom_padding = action_top - preview_bottom;
    const int preview_height = preview_bottom - preview_top;
    const int preview_width = preview_right - preview_left;
    require(top_padding > 0 && std::abs(top_padding - bottom_padding) <= 2 &&
                std::abs(right_padding - top_padding - (preview_height - preview_width) / 2.0f) <= 2,
            "Portrait artwork must be centered in the square preview");
    require(std::abs(preview_width - preview_height * .6f) <= 1,
            "The preview must preserve the portrait artwork's aspect ratio");
    int panel_bottom = image->h - 1;
    while (panel_bottom > preview_bottom && shade(x, panel_bottom) != 32)
    {
        --panel_bottom;
    }
    return {panel_bottom + 1 - panel_top, preview_height};
}

int main()
{
    try
    {
        int requests = 0;
        SteamGridDB client("testkey", [&](const std::string& url, const std::string& key)
        {
            ++requests;
            if (requests == 1)
            {
                require(url.ends_with("/search/autocomplete/Test%20%26%20Game"), "Search query was not encoded");
                require(key == "testkey", "Search did not use the configured key");
                return std::string(R"({"success":true,"data":[{"id":1,"name":"Wrong"},{"id":2,"name":"Test & Game"}]})");
            }
            if (requests == 2)
            {
                require(url.find("/grids/game/2?") != std::string::npos, "Exact title match was not preferred");
                require(url.ends_with("&dimensions=512x512,1024x1024&styles=alternate"), "Alternate square art was not preferred");
                return std::string(R"({"success":true,"data":[]})");
            }
            if (requests == 3)
            {
                require(url.ends_with("&dimensions=512x512,1024x1024"), "Square fallback was not used");
                return std::string(R"({"success":true,"data":[]})");
            }
            if (requests == 4)
            {
                require(url.ends_with("/icons/game/2?types=static&mimes=image/png") && key == "testkey",
                        "PNG icons must be requested before non-square grids");
                return std::string(R"({"success":true,"data":[]})");
            }
            if (requests == 5)
            {
                require(url.ends_with("/grids/game/2?types=static&mimes=image/png,image/jpeg"),
                        "Final fallback did not request grids in supported formats");
                return std::string(R"({"success":true,"data":[{"url":"https://s3.amazonaws.com/steamgriddb/grid/art.png"}]})");
            }
            require(key.empty() && url == "https://s3.amazonaws.com/steamgriddb/grid/art.png", "CDN request leaked the API key");
            return std::string("image bytes");
        });
        require(client.import_image("Test & Game") == "image bytes" && requests == 6, "Fallback download failed");
        SteamGridDB filtered("testkey", [](const std::string& url, const std::string& key)
        {
            if (key.empty())
            {
                require(url == "https://cdn2.steamgriddb.com/grid/art.png", "An unapproved artwork URL was requested");
                return std::string("approved image");
            }
            return std::string(R"({"success":true,"data":[
                {"url":"http://cdn2.steamgriddb.com/grid/art.png"},
                {"url":"https://cdn2.steamgriddb.com.example/grid/art.png"},
                {"url":"https://cdn2.steamgriddb.com@example.com/grid/art.png"},
                {"url":"https://user@cdn2.steamgriddb.com/grid/art.png"},
                {"url":"https://cdn2.steamgriddb.com:444/grid/art.png"},
                {"url":"https://cdn2.steamgriddb.com/other/art.png"},
                {"url":"https://s3.amazonaws.com/other/grid/art.png"},
                {"url":"https://s3.amazonaws.com/steamgriddb/grid/../../other/art.png"},
                {"url":"https://s3.amazonaws.com/steamgriddb/grid/%2e%2e/%2e%2e/other/art.png"},
                {"url":"https://cdn2.steamgriddb.com/grid/art.png"}
            ]})");
        });
        require(filtered.image(2) == "approved image", "No approved artwork URL was selected");

        for (const auto* response : {"broken", R"({"success":false,"data":[]})", R"({"success":true,"data":{}})"})
        {
            bool rejected = false;
            try
            {
                SteamGridDB invalid("testkey", [response](const auto&, const auto&) { return std::string(response); });
                invalid.search("Game");
            }
            catch (const std::exception&)
            {
                rejected = true;
            }
            require(rejected, "Invalid API response was accepted");
        }
        require(SDL_Init(SDL_INIT_VIDEO), SDL_GetError());
        TestDirectory directory("cabinet-steamgriddb");
        const auto profile = directory.path / "profile";
        const auto rom = directory.path / std::string(120, 'a') / "Imported Title.gbc";
        fs::create_directories(rom.parent_path());
        std::ofstream(rom) << "ROM fixture";
        auto* surface = SDL_CreateSurface(24, 40, SDL_PIXELFORMAT_RGBA32);
        require(surface, SDL_GetError());
        require(SDL_FillSurfaceRect(surface, nullptr, SDL_MapSurfaceRGBA(surface, 0, 220, 0, 255)), SDL_GetError());
        const auto png = directory.path / "cover.png";
        require(SDL_SavePNG(surface, png.c_str()), SDL_GetError());
        SDL_DestroySurface(surface);
        std::ifstream input(png, std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        auto* window = SDL_CreateWindow("SteamGridDB test", 1200, 800, SDL_WINDOW_HIDDEN);
        require(window, SDL_GetError());
        auto* renderer = SDL_CreateRenderer(window, nullptr);
        require(renderer, SDL_GetError());
        std::atomic<int> searches = 0;
        SteamGridDB::Request request = [&](const std::string& url, const std::string& key)
        {
            if (url.find("/search/autocomplete/") != std::string::npos)
            {
                require(url.ends_with("/Imported%20Title"), "Import did not use the game title as its query");
                require(key == "testkey", "Saved API key did not survive restart");
                ++searches;
                return std::string(R"({"success":true,"data":[{"id":123,"name":"Imported Title"}]})");
            }
            if (url.find("/grids/game/") != std::string::npos)
            {
                require(url.find("&dimensions=") != std::string::npos, "Non-square grids were requested despite an available icon");
                return std::string(R"({"success":true,"data":[]})");
            }
            if (url.find("/icons/game/") != std::string::npos)
            {
                return std::string(R"({"success":true,"data":[{"url":"https://cdn2.steamgriddb.com/file/sgdb-cdn/icon/cover.png"}]})");
            }
            require(key.empty(), "Image request included credentials");
            return bytes;
        };
        {
            Home home(window, renderer, profile, "/unused", {}, request);
            key(home, SDL_SCANCODE_ESCAPE);
            down(home, 2);
            key(home, SDL_SCANCODE_RETURN);
            key(home, SDL_SCANCODE_RETURN);
            SDL_Event event{};
            event.type = SDL_EVENT_TEXT_INPUT;
            event.text.text = "testkey";
            home.event(event);
            home.draw();
            key(home, SDL_SCANCODE_RETURN);
            down(home, 1);
            key(home, SDL_SCANCODE_RETURN);
            require(save_storage::read(profile / "steamgriddb/key.conf").at("api_key") == "testkey", "Menu did not save the key");
            require((fs::status(profile / "steamgriddb").permissions() & fs::perms::others_all) == fs::perms::none,
                    "Credentials directory allows access to other users");
        }
        {
            Home home(window, renderer, profile, "/unused", {}, request);
            home.select_system("gb");
            home.import_file(rom);
            settle(home);
            home.draw();
            require(searches == 1, "Import did not automatically fetch artwork");
            const auto [add_height, add_preview_height] = check_editor_preview(renderer);
            Library library(profile / "library.sqlite3");
            require(library.games().empty(), "Artwork fetch saved the unconfirmed import");
            down(home, 5);
            key(home, SDL_SCANCODE_RETURN);
            require(library.games().size() == 1, "Import did not save after artwork arrived");
            const auto owned = profile / "boxart" / (library.games()[0].save_id + ".jxl");
            require(fs::is_regular_file(owned), "Imported artwork was not persisted");
            // Reopen the picker and choose a game through the real UI handlers.
            down(home, 1);
            key(home, SDL_SCANCODE_RETURN);
            home.draw();
            const auto [details_height, details_preview_height] = check_editor_preview(renderer);
            require(details_height > add_height && details_preview_height > add_preview_height,
                    "The dialog and preview must grow to fit the wrapped path and action rows");
            down(home, 4);
            key(home, SDL_SCANCODE_RETURN);
            settle(home);
            home.draw();
            key(home, SDL_SCANCODE_RETURN);
            settle(home);
            down(home, 3);
            key(home, SDL_SCANCODE_RETURN);
            require(searches == 2 && fs::is_regular_file(owned), "Manual game picker did not save artwork");
            // A cancelled import must not apply its late download to another entry.
            home.import_file(rom);
            home.tick();
            key(home, SDL_SCANCODE_ESCAPE);
            settle(home);
            require(library.games().size() == 1 && searches == 3, "Cancelled lookup changed the library");
            const auto other_rom = directory.path / "other" / rom.filename();
            fs::create_directories(other_rom.parent_path());
            std::ofstream(other_rom) << "Other ROM fixture";
            home.import_file(other_rom);
            down(home, 4);
            key(home, SDL_SCANCODE_RETURN); // Cancel the queued lookup.
            settle(home);
            down(home, 1);
            key(home, SDL_SCANCODE_RETURN);
            require(library.games().size() == 2 && searches == 3, "Cancelling a queued lookup still sent a search");
            const auto games = library.games();
            const auto other = std::find_if(games.begin(), games.end(), [&](const Game& game) { return game.path == other_rom; });
            require(other != games.end() && !fs::exists(profile / "boxart" / (other->save_id + ".jxl")),
                    "Cancelled artwork leaked into another import");
            key(home, SDL_SCANCODE_ESCAPE);
            key(home, SDL_SCANCODE_ESCAPE);
            down(home, 2);
            key(home, SDL_SCANCODE_RETURN);
            down(home, 2);
            key(home, SDL_SCANCODE_RETURN);
            require(save_storage::read(profile / "steamgriddb/key.conf").at("api_key").empty(), "Menu did not remove the API key");
        }
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        std::cout << "SteamGridDB preference, fallback, credentials and automatic import passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
