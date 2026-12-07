/*
 * Graphics drawn on top of the video, such as markers or crosshairs.
 *
 * The overlay is drawn with the SDL renderer after the video frame, so it
 * never changes the video data itself. Positions are fractions of the video
 * size (0.0 to 1.0), and sizes are in video pixels: the overlay scales with
 * the video when the window is resized.
 */
#pragma once

#include <SDL2/SDL.h>

#include <vector>

class Overlay {
public:
    /* A disabled overlay draws nothing. Overlays start enabled. */
    void set_enabled(bool enabled) { enabled_ = enabled; }
    bool enabled() const { return enabled_; }

    /* Adds a filled dot centred at (x, y), given as fractions of the video
     * width and height: (0.5, 0.5) is the middle of the video. */
    void add_dot(float x, float y, int radius, SDL_Color color);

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

    bool enabled_ = true;
    std::vector<Dot> dots_;
};
