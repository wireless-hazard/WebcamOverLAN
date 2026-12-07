/*
 * Graphics drawn on top of the video, such as markers or a timestamp.
 *
 * The overlay is drawn with the SDL renderer after the video frame, so it
 * never changes the video data itself. Positions are fractions of the video
 * size (0.0 to 1.0), and sizes are in video pixels: the overlay scales with
 * the video when the window is resized.
 *
 * Which elements are shown can be chosen by name (see OverlayKind):
 *   dot       a red dot in the middle of the video
 *   datetime  the current date and time in the top-left corner, like a
 *             security camera
 */
#pragma once

#include <SDL2/SDL.h>

#include <string>
#include <vector>

/* The ready-made overlay elements that can be chosen by name. */
enum class OverlayKind {
    Dot,      /* "dot" */
    DateTime, /* "datetime" */
};

/* The names accepted by parse_overlay_list(), for help messages: "dot, datetime". */
extern const char *const kOverlayKindNames;

/* Parses a comma-separated list of names, such as "dot,datetime", into kinds.
 * On an unknown or empty name, stores it in bad_name and returns false. */
bool parse_overlay_list(const std::string &list, std::vector<OverlayKind> &kinds,
                        std::string &bad_name);

class Overlay {
public:
    enum class Corner { TopLeft, TopRight, BottomLeft, BottomRight };

    /* A disabled overlay draws nothing. Overlays start enabled. */
    void set_enabled(bool enabled) { enabled_ = enabled; }
    bool enabled() const { return enabled_; }

    /* Adds a ready-made element, with its standard look and position. */
    void add(OverlayKind kind);

    /* Adds a filled dot centred at (x, y), given as fractions of the video
     * width and height: (0.5, 0.5) is the middle of the video. */
    void add_dot(float x, float y, int radius, SDL_Color color);

    /* Adds the current date and time ("2026-12-07 14:03:59", local time of
     * this computer) in a corner, on a see-through dark box. scale is the
     * size of one font pixel in video pixels; 0 picks it from the video
     * height (2 at 480 lines). The time is read each time the overlay is
     * drawn, so it updates with every video frame. */
    void add_datetime(Corner corner, int scale, SDL_Color color);

    /* Removes everything from the overlay. */
    void clear();

    /* Draws the overlay. Call after the video frame has been copied to the
     * renderer and before SDL_RenderPresent(). video_w and video_h are the
     * video size, which is also the renderer's logical size. */
    void draw(SDL_Renderer *renderer, int video_w, int video_h) const;

private:
    struct Dot {
        float x, y;
        int radius;
        SDL_Color color;
    };
    struct DateTime {
        Corner corner;
        int scale;
        SDL_Color color;
    };

    bool enabled_ = true;
    std::vector<Dot> dots_;
    std::vector<DateTime> datetimes_;
};
