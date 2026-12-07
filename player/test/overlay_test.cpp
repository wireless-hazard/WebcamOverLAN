/*
 * Shows the player's overlay on its own, without a video stream.
 *
 * Opens a 640x480 window, the size of the video sent by sender.cpp, and draws
 * the chosen overlay elements over a checkerboard. The checkerboard stands in
 * for the video, so you can see the overlay is drawn on top of it and where it
 * sits in the picture. Resize the window to see the overlay scale with the
 * video.
 *
 * Build: make tests      (from the player/ folder)
 * Run:   ./test/overlay_test [LIST]
 *        LIST is a comma-separated list of overlay elements, the same names
 *        as the player's --overlay=LIST: dot, datetime.
 *        Default: dot,datetime (everything).
 * Keys:  q / Esc to quit.
 */

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../overlay.hpp"

/* Same size as the transmitted video (kWidth x kHeight in sender.cpp). */
constexpr int kWidth = 640;
constexpr int kHeight = 480;
constexpr int kSquare = 40; /* checkerboard square size, in video pixels */

/* Stand-in for the video: a grey checkerboard. */
static void draw_background(SDL_Renderer *renderer)
{
    for (int y = 0; y < kHeight; y += kSquare) {
        for (int x = 0; x < kWidth; x += kSquare) {
            Uint8 shade = ((x / kSquare + y / kSquare) % 2) ? 90 : 60;
            SDL_SetRenderDrawColor(renderer, shade, shade, shade, 255);
            SDL_Rect square = { x, y, kSquare, kSquare };
            SDL_RenderFillRect(renderer, &square);
        }
    }
}

int main(int argc, char *argv[])
{
    const std::string list = argc > 1 ? argv[1] : "dot,datetime";
    std::vector<OverlayKind> kinds;
    std::string bad;
    if (argc > 2 || !parse_overlay_list(list, kinds, bad)) {
        if (argc <= 2)
            std::fprintf(stderr, "Unknown overlay '%s'.\n", bad.c_str());
        std::fprintf(stderr, "Usage: %s [LIST]   LIST: comma-separated list of %s\n", argv[0],
                     kOverlayKindNames);
        return 1;
    }

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    const std::string title = "Overlay test (640x480): " + list;
    SDL_Window *window = SDL_CreateWindow(title.c_str(), SDL_WINDOWPOS_UNDEFINED,
                                          SDL_WINDOWPOS_UNDEFINED, kWidth, kHeight,
                                          SDL_WINDOW_RESIZABLE);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, -1, 0) : nullptr;
    if (!renderer) {
        std::fprintf(stderr, "Could not create window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    /* Like the player: draw in video pixels, scaled to the window with black bars. */
    SDL_RenderSetLogicalSize(renderer, kWidth, kHeight);

    /* The same elements the player shows with --overlay=LIST. */
    Overlay overlay;
    for (OverlayKind kind : kinds)
        overlay.add(kind);

    auto present = [&]() {
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        draw_background(renderer);
        overlay.draw(renderer, kWidth, kHeight);
        SDL_RenderPresent(renderer);
    };
    present();

    /* The player redraws with every video frame. Here there is no video, so
     * redraw 4 times a second to keep the clock running (a new second shows
     * within 250 ms), and whenever the window needs it. */
    constexpr Uint32 kRedrawMs = 250;
    Uint32 next_redraw = SDL_GetTicks() + kRedrawMs;
    bool quit = false;
    while (!quit) {
        SDL_Event ev;
        int wait_ms = (int)(next_redraw - SDL_GetTicks());
        if (SDL_WaitEventTimeout(&ev, wait_ms > 0 ? wait_ms : 0)) {
            if (ev.type == SDL_QUIT)
                quit = true;
            else if (ev.type == SDL_KEYDOWN &&
                     (ev.key.keysym.sym == SDLK_ESCAPE || ev.key.keysym.sym == SDLK_q))
                quit = true;
            else if (ev.type == SDL_WINDOWEVENT)
                present();
        }
        if (!quit && (int)(SDL_GetTicks() - next_redraw) >= 0) {
            present();
            next_redraw = SDL_GetTicks() + kRedrawMs;
        }
    }

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
