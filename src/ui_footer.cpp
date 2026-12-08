#include "ui_footer.h"
#include <algorithm>

Footer::Footer(float width, float height)
    : width(width), height(height), margin(std::max(24.0f, width * .045f)),
      text_size(std::max(16, static_cast<int>(21 * std::min(width / 1280.0f, height / 720.0f)))),
      compact(width < 760),
      bar_height(compact ? text_size * 2.0f + 34 : std::max(44.0f, 44 * std::min(width / 1280.0f, height / 720.0f)))
{
}

void Footer::draw(SDL_Renderer* renderer, TextRenderer& text, const std::string& description,
                  std::span<const FooterPrompt> prompts, const std::function<void(SDL_FRect, int)>& hit) const
{
    const float top = height - bar_height;
    const SDL_FRect rect{0, top, width, bar_height};
    SDL_SetRenderDrawColor(renderer, 16, 16, 16, 255);
    SDL_RenderFillRect(renderer, &rect);
    const SDL_Color white{255, 255, 255, 255};
    const float icon_size = text_size * 1.35f, gap = text_size * .35f;
    const float between = text_size, lift = text_size * .15f;
    auto prompt_width = [&](const FooterPrompt& prompt)
    {
        return (*prompt.icon ? icon_size + gap : 0) + text.width(prompt.title, text_size);
    };
    float x = width - margin + between;
    for (const auto& prompt : prompts)
    {
        x -= prompt_width(prompt) + between;
    }
    const float prompt_y = (compact ? height - text_size - 14 : top + (bar_height - text_size) / 2 - 2) - lift;
    text.draw(margin, top + (compact ? 6 : (bar_height - text_size) / 2 - 2) - lift,
              description, text_size, white, compact ? width - margin * 2 : x - margin - between);
    for (const auto& prompt : prompts)
    {
        const float size = prompt_width(prompt);
        if (prompt.action != -1)
        {
            hit({x, prompt_y - 4, size, icon_size + 8}, prompt.action);
        }
        const float inset = *prompt.icon ? icon_size + gap : 0;
        if (*prompt.icon)
        {
            text.icon(x, prompt_y + lift - (icon_size - text_size) / 2 + 2, icon_size, prompt.icon);
        }
        text.draw(x + inset, prompt_y, prompt.title, text_size, white);
        x += size + between;
    }
}
