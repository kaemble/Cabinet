#pragma once
#include <SDL3/SDL.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <tuple>

class BoxArt
{
public:
    BoxArt(SDL_Renderer* renderer, const std::filesystem::path& data);
    void set_renderer(SDL_Renderer* value);
    void select(const std::filesystem::path& source);
    void select_data(const std::string& data);
    void save(const std::string& game_id);
    void reset();
    bool pending() const;
    bool draw(const std::string& game_id, const SDL_FRect& area, bool preview = false);
    std::filesystem::path file(const std::string& game_id) const;

private:
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    using Texture = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;
    void stage(SDL_Surface* image);
    Texture make_texture(SDL_Surface* image) const;
    SDL_Texture* texture_for(const std::string& game_id, int width, int height, bool preview);
    struct CacheEntry
    {
        Texture texture;
        std::size_t bytes;
        std::uint64_t last_used;
    };
    SDL_Renderer* renderer;
    std::filesystem::path directory;
    Surface selected{nullptr, SDL_DestroySurface};
    Texture preview_texture{nullptr, SDL_DestroyTexture};
    std::map<std::tuple<std::string, int, int>, CacheEntry> textures;
    std::size_t cached_bytes = 0;
    std::uint64_t access_count = 0;
};

bool boxart_image(const std::filesystem::path& path);
