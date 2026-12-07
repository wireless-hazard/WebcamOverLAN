/*
 * Shows the player's overlay on its own, without a video stream.
 *
 * Opens a 640x480 window, the size of the video sent by sender.cpp, and draws
 * the same overlay as main.cpp over a checkerboard. The checkerboard stands in
 * for the video, so you can see the overlay is drawn on top of it and where it
 * sits in the picture. Resize the window to see the overlay scale with the
 * video.
 *
 * Build: make tests      (from the player/ folder)
 * Run:   ./test/overlay_test
 * Keys:  q / Esc to quit.
 */

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

#include <cstdio>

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

int main()
{
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window *window = SDL_CreateWindow("Overlay test (640x480)", SDL_WINDOWPOS_UNDEFINED,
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

    /* The same overlay as main.cpp. */
    Overlay overlay;
    overlay.add_dot(0.5f, 0.5f, 6, SDL_Color{ 255, 0, 0, 255 });

    auto present = [&]() {
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        draw_background(renderer);
        overlay.draw(renderer, kWidth, kHeight);
        SDL_RenderPresent(renderer);
    };
    present();

    /* Nothing moves, so only redraw when the window needs it. */
    bool quit = false;
    SDL_Event ev;
    while (!quit && SDL_WaitEvent(&ev)) {
        if (ev.type == SDL_QUIT)
            quit = true;
        else if (ev.type == SDL_KEYDOWN &&
                 (ev.key.keysym.sym == SDLK_ESCAPE || ev.key.keysym.sym == SDLK_q))
            quit = true;
        else if (ev.type == SDL_WINDOWEVENT)
            present();
    }

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
