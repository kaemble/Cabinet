#include "steamgriddb.h"
#include <SDL3/SDL_stdinc.h>
#include <algorithm>
#include <cctype>
#include <curl/curl.h>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string_view>

namespace
{
const std::string api_url = "https://www.steamgriddb.com/api/v2";
struct Response
{
    std::string body;
    std::size_t limit;
};

bool allowed_artwork_url(const std::string& url)
{
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> parsed(curl_url(), curl_url_cleanup);
    if (!parsed || url.find('\0') != std::string::npos ||
        curl_url_set(parsed.get(), CURLUPART_URL, url.c_str(), CURLU_DISALLOW_USER) != CURLUE_OK)
    {
        return false;
    }
    const auto part = [&](CURLUPart name, unsigned flags = 0)
    {
        char* value = nullptr;
        if (curl_url_get(parsed.get(), name, &value, flags) != CURLUE_OK)
        {
            return std::string{};
        }
        std::unique_ptr<char, decltype(&curl_free)> text(value, curl_free);
        return std::string(text.get());
    };
    if (part(CURLUPART_SCHEME) != "https" || part(CURLUPART_PORT, CURLU_DEFAULT_PORT) != "443")
    {
        return false;
    }
    const auto host = part(CURLUPART_HOST);
    const auto path = part(CURLUPART_PATH);
    // Keep the server from interpreting the path differently from libcurl.
    if (path.find_first_of("%\\") != std::string::npos || path.find("//") != std::string::npos)
    {
        return false;
    }
    const auto under = [&](std::string_view prefix)
    {
        return path.starts_with(prefix) && path.size() > prefix.size();
    };
    if (SDL_strcasecmp(host.c_str(), "cdn2.steamgriddb.com") == 0)
    {
        return under("/grid/") || under("/icon/") ||
               under("/file/sgdb-cdn/grid/") || under("/file/sgdb-cdn/icon/");
    }
    return SDL_strcasecmp(host.c_str(), "s3.amazonaws.com") == 0 && under("/steamgriddb/grid/");
}

std::string get(const std::string& url, const std::string& key)
{
    static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (initialized != CURLE_OK)
    {
        throw std::runtime_error("Cannot initialize SteamGridDB networking");
    }
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl)
    {
        throw std::runtime_error("Cannot create SteamGridDB request");
    }
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
        key.empty() ? nullptr : curl_slist_append(nullptr, ("Authorization: Bearer " + key).c_str()), curl_slist_free_all);
    if (!key.empty() && !headers)
    {
        throw std::runtime_error("Cannot authorize SteamGridDB request");
    }
    Response response{{}, (key.empty() ? 32 : 2) * 1024u * 1024u};
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "Cabinet/1.0");
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 25L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, +[](char* data, std::size_t size, std::size_t count, void* target) -> std::size_t
    {
        auto& result = *static_cast<Response*>(target);
        const auto bytes = size * count;
        if (bytes > result.limit - result.body.size())
        {
            return 0;
        }
        try
        {
            result.body.append(data, bytes);
            return bytes;
        }
        catch (...)
        {
            return 0;
        }
    });
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response);
    const auto status = curl_easy_perform(curl.get());
    long code = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &code);
    if (!key.empty() && (code == 401 || code == 403))
    {
        throw std::runtime_error("SteamGridDB rejected the API key. Update it in the Cabinet menu.");
    }
    if (status != CURLE_OK || code != 200)
    {
        throw std::runtime_error("SteamGridDB request failed. Check your connection and try again.");
    }
    return std::move(response.body);
}

nlohmann::json data(const std::string& response)
{
    const auto result = nlohmann::json::parse(response, nullptr, false);
    if (!result.is_object() || !result.contains("success") || result["success"] != true ||
        !result.contains("data") || !result["data"].is_array())
    {
        throw std::runtime_error("SteamGridDB returned an invalid response");
    }
    return result["data"];
}

std::string encode(const std::string& title)
{
    const char* hex = "0123456789ABCDEF";
    std::string result;
    for (unsigned char c : title)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~')
        {
            result += static_cast<char>(c);
        }
        else
        {
            result += '%';
            result += hex[c >> 4];
            result += hex[c & 15];
        }
    }
    return result;
}
}

SteamGridDB::SteamGridDB(std::string api_key, Request request)
    : api_key(std::move(api_key)), request(request ? std::move(request) : get)
{
    if (this->api_key.empty() || !std::all_of(this->api_key.begin(), this->api_key.end(), [](unsigned char c)
                                          {
                                              return std::isalnum(c);
                                          }))
    {
        throw std::runtime_error("Add a SteamGridDB API key in the Cabinet menu first.");
    }
}

std::vector<SteamGridGame> SteamGridDB::search(const std::string& title) const
{
    if (title.empty())
    {
        throw std::runtime_error("Enter a game title to search SteamGridDB");
    }
    std::vector<SteamGridGame> games;
    for (const auto& game : data(request(api_url + "/search/autocomplete/" + encode(title), api_key)))
    {
        if (game.is_object() && game.contains("id") && game["id"].is_number_integer() &&
            game["id"].get<std::int64_t>() > 0 && game.contains("name") && game["name"].is_string())
        {
            games.push_back({game["id"].get<std::int64_t>(), game["name"].get<std::string>()});
        }
    }
    return games;
}

std::string SteamGridDB::image(std::int64_t game_id) const
{
    const auto game = "/game/" + std::to_string(game_id);
    const auto grids = api_url + "/grids" + game + "?types=static&mimes=image/png,image/jpeg";
    const auto icons = api_url + "/icons" + game + "?types=static&mimes=image/png";
    for (const auto& endpoint : {grids + "&dimensions=512x512,1024x1024&styles=alternate",
                                 grids + "&dimensions=512x512,1024x1024", icons, grids})
    {
        for (const auto& artwork : data(request(endpoint, api_key)))
        {
            if (!artwork.is_object() || !artwork.contains("url") || !artwork["url"].is_string())
            {
                continue;
            }
            const auto url = artwork["url"].get<std::string>();
            if (!allowed_artwork_url(url))
            {
                continue;
            }
            // Artwork lives on a CDN and must never receive the API credential.
            return request(url, {});
        }
    }
    throw std::runtime_error("No supported box art found on SteamGridDB");
}

std::string SteamGridDB::import_image(const std::string& title) const
{
    const auto games = search(title);
    if (games.empty())
    {
        throw std::runtime_error("No games found on SteamGridDB for " + title);
    }
    const auto exact = std::find_if(games.begin(), games.end(), [&](const SteamGridGame& game)
    {
        return SDL_strcasecmp(game.name.c_str(), title.c_str()) == 0;
    });
    return image((exact == games.end() ? games.front() : *exact).id);
}
