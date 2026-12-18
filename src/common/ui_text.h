#pragma once
#include <cstdint>
#include <cstddef>
#include <SDL3/SDL.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <array>
#include <map>
#include <string>

class TextRenderer
{
public:
    explicit TextRenderer(SDL_Renderer* renderer, float width_scale = 1.0f);
    ~TextRenderer();
    TextRenderer(const TextRenderer&) = delete;
    TextRenderer& operator=(const TextRenderer&) = delete;
    void set_renderer(SDL_Renderer* value);
    void draw(float x, float y, const std::string& text, int size, SDL_Color color, float max_width = 10000);
    void icon(float x, float y, float size, const std::string& name);
    float width(const std::string& text, int size);

private:
    struct Glyph
    {
        SDL_Texture* texture = nullptr;
        int width = 0, height = 0, left = 0, top = 0, advance = 0;
    };
    SDL_Renderer* renderer;
    float width_scale;
    FT_Library library = nullptr;
    std::array<FT_Face, 3> faces{};
    std::map<std::pair<int, std::uint32_t>, Glyph> glyphs;
    std::map<std::string, SDL_Texture*> icons;
    FT_Face font_face(std::size_t index);
    Glyph& glyph(std::uint32_t code, int size);
};
