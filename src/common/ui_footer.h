#pragma once
#include "ui_text.h"
#include <functional>
#include <span>

struct FooterPrompt
{
    const char* icon;
    const char* title;
    int action = -1;
};

class Footer
{
public:
    Footer(float width, float height);
    void draw(SDL_Renderer* renderer, TextRenderer& text, const std::string& description,
              std::span<const FooterPrompt> prompts, const std::function<void(SDL_FRect, int)>& hit) const;
    const float width, height, margin;
    const int text_size;
    const bool compact;
    const float bar_height;
};
