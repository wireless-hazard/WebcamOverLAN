#include "overlay.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>

/* ---- Choosing elements by name ---- */

const char *const kOverlayKindNames = "dot, datetime";

static bool kind_from_name(const std::string &name, OverlayKind &kind)
{
    if (name == "dot")
        kind = OverlayKind::Dot;
    else if (name == "datetime")
        kind = OverlayKind::DateTime;
    else
        return false;
    return true;
}

bool parse_overlay_list(const std::string &list, std::vector<OverlayKind> &kinds,
                        std::string &bad_name)
{
    kinds.clear();
    size_t start = 0;
    while (true) {
        size_t comma = list.find(',', start);
        std::string name = list.substr(start, comma == std::string::npos ? std::string::npos
                                                                         : comma - start);
        OverlayKind kind;
        if (!kind_from_name(name, kind)) {
            bad_name = name;
            return false;
        }
        if (std::find(kinds.begin(), kinds.end(), kind) == kinds.end())
            kinds.push_back(kind); /* ignore repeats */
        if (comma == std::string::npos)
            return true;
        start = comma + 1;
    }
}

/* ---- Adding elements ---- */

void Overlay::add(OverlayKind kind)
{
    switch (kind) {
    case OverlayKind::Dot:
        add_dot(0.5f, 0.5f, 6, SDL_Color{ 255, 0, 0, 255 });
        break;
    case OverlayKind::DateTime:
        add_datetime(Corner::TopLeft, 0, SDL_Color{ 255, 255, 255, 255 });
        break;
    }
}

void Overlay::add_dot(float x, float y, int radius, SDL_Color color)
{
    dots_.push_back({ x, y, radius, color });
}

void Overlay::add_datetime(Corner corner, int scale, SDL_Color color)
{
    datetimes_.push_back({ corner, scale, color });
}

void Overlay::clear()
{
    dots_.clear();
    datetimes_.clear();
}

/* ---- Drawing ---- */

/* SDL2 has no circle primitive: draw one horizontal line per row. */
static void fill_circle(SDL_Renderer *renderer, int cx, int cy, int radius)
{
    for (int dy = -radius; dy <= radius; dy++) {
        int dx = (int)std::lround(std::sqrt((double)radius * radius - (double)dy * dy));
        SDL_RenderDrawLine(renderer, cx - dx, cy + dy, cx + dx, cy + dy);
    }
}

/*
 * A tiny 5x7 pixel font with only the characters a date and time need, so no
 * font library or font file is required. Each glyph is 7 rows; in each row,
 * bit 4 (0x10) is the leftmost pixel and bit 0 the rightmost.
 */
constexpr int kGlyphW = 5;
constexpr int kGlyphH = 7;
constexpr int kAdvance = kGlyphW + 1; /* one blank column between characters */

static const uint8_t *glyph(char c)
{
    static const uint8_t digits[10][kGlyphH] = {
        { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, /* 0 */
        { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* 1 */
        { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F }, /* 2 */
        { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E }, /* 3 */
        { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, /* 4 */
        { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, /* 5 */
        { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, /* 6 */
        { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, /* 7 */
        { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, /* 8 */
        { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C }, /* 9 */
    };
    static const uint8_t dash[kGlyphH] = { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 };
    static const uint8_t colon[kGlyphH] = { 0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00 };
    static const uint8_t slash[kGlyphH] = { 0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10 };
    static const uint8_t blank[kGlyphH] = { 0 };

    if (c >= '0' && c <= '9')
        return digits[c - '0'];
    switch (c) {
    case '-': return dash;
    case ':': return colon;
    case '/': return slash;
    default: return blank; /* space and anything unknown */
    }
}

/* Draws text with its top-left corner at (x, y), each font pixel a scale x scale square. */
static void draw_text(SDL_Renderer *renderer, const char *text, int x, int y, int scale)
{
    std::vector<SDL_Rect> rects; /* one batch for the whole string */
    for (int i = 0; text[i]; i++) {
        const uint8_t *rows = glyph(text[i]);
        for (int row = 0; row < kGlyphH; row++)
            for (int col = 0; col < kGlyphW; col++)
                if (rows[row] & (0x10 >> col))
                    rects.push_back({ x + (i * kAdvance + col) * scale, y + row * scale,
                                      scale, scale });
    }
    if (!rects.empty())
        SDL_RenderFillRects(renderer, rects.data(), (int)rects.size());
}

static void draw_datetime(SDL_Renderer *renderer, Overlay::Corner corner, int scale_setting,
                          SDL_Color color, int video_w, int video_h)
{
    /* Local time of this computer, e.g. "2026-12-07 14:03:59". */
    char text[32];
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local);

    const int scale = scale_setting > 0 ? scale_setting : std::max(1, video_h / 240);
    const int len = (int)std::strlen(text);
    const int text_w = (len * kAdvance - 1) * scale;
    const int text_h = kGlyphH * scale;
    const int pad = 2 * scale;    /* box padding around the text */
    const int margin = 4 * scale; /* box distance from the video edges */
    const int box_w = text_w + 2 * pad;
    const int box_h = text_h + 2 * pad;

    const bool right = corner == Overlay::Corner::TopRight ||
                       corner == Overlay::Corner::BottomRight;
    const bool bottom = corner == Overlay::Corner::BottomLeft ||
                        corner == Overlay::Corner::BottomRight;
    const int box_x = right ? video_w - margin - box_w : margin;
    const int box_y = bottom ? video_h - margin - box_h : margin;

    /* See-through dark box, so the text is readable on any picture. */
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 128);
    SDL_Rect box = { box_x, box_y, box_w, box_h };
    SDL_RenderFillRect(renderer, &box);

    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);
    draw_text(renderer, text, box_x + pad, box_y + pad, scale);
}

void Overlay::draw(SDL_Renderer *renderer, int video_w, int video_h) const
{
    if (!enabled_ || (dots_.empty() && datetimes_.empty()) || video_w <= 0 || video_h <= 0)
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
    for (const DateTime &dt : datetimes_)
        draw_datetime(renderer, dt.corner, dt.scale, dt.color, video_w, video_h);

    SDL_SetRenderDrawColor(renderer, r, g, b, a);
    SDL_SetRenderDrawBlendMode(renderer, blend);
}
