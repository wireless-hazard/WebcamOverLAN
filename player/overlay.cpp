#include "overlay.hpp"

#include <cmath>

void Overlay::add_dot(float x, float y, int radius, SDL_Color color)
{
    dots_.push_back({ x, y, radius, color });
}

void Overlay::clear() { dots_.clear(); }

/* SDL2 has no circle primitive: draw one horizontal line per row. */
static void fill_circle(SDL_Renderer *renderer, int cx, int cy, int radius)
{
    for (int dy = -radius; dy <= radius; dy++) {
        int dx = (int)std::lround(std::sqrt((double)radius * radius - (double)dy * dy));
        SDL_RenderDrawLine(renderer, cx - dx, cy + dy, cx + dx, cy + dy);
    }
}

void Overlay::draw(SDL_Renderer *renderer, int video_w, int video_h) const
{
    if (!enabled_ || dots_.empty() || video_w <= 0 || video_h <= 0)
        return;

    /* SDL_RenderClear() uses the draw colour, so restore it afterwards. */
    Uint8 r, g, b, a;
    SDL_BlendMode blend;
    SDL_GetRenderDrawColor(renderer, &r, &g, &b, &a);
    SDL_GetRenderDrawBlendMode(renderer, &blend);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND); /* honour alpha */

    for (const Dot &dot : dots_) {
        SDL_SetRenderDrawColor(renderer, dot.color.r, dot.color.g, dot.color.b, dot.color.a);
        fill_circle(renderer, (int)std::lround(dot.x * video_w),
                    (int)std::lround(dot.y * video_h), dot.radius);
    }

    SDL_SetRenderDrawColor(renderer, r, g, b, a);
    SDL_SetRenderDrawBlendMode(renderer, blend);
}
