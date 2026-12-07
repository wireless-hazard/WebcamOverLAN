/*
 * Shows the player's noise on its own, as a video, without a video stream.
 *
 * Opens a 640x480 window, the size of the video sent by sender.cpp, and plays
 * a flat mid-grey picture at 30 fps with the player's NoiseFilter applied to
 * every frame. With nothing else in the picture, what you see is exactly the
 * noise the player would add to the camera video. Each frame gets new noise,
 * just as each video frame would.
 *
 * It uses the same path as the player: a YUV 4:2:0 AVFrame, NoiseFilter::apply(),
 * then an SDL YUV texture.
 *
 * Build: make tests      (from the player/ folder)
 * Run:   ./test/noise_test
 * Keys:  Up / Down to change the strength, q / Esc to quit.
 */

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <cstdio>
#include <cstring>

#include "../noise.hpp"

/* Same size and frame rate as the transmitted video (sender.cpp). */
constexpr int kWidth = 640;
constexpr int kHeight = 480;
constexpr int kFramerate = 30;

constexpr int kStartStrength = 20; /* same strength as main.cpp */
constexpr int kStrengthStep = 5;
constexpr Uint8 kGrey = 128;       /* mid-grey, so noise can go both darker and lighter */

/* Fills the frame with flat mid-grey: Y = 128, and U = V = 128 (no colour). */
static void fill_grey(AVFrame *frame)
{
    for (int plane = 0; plane < 3; plane++) {
        const int w = plane ? frame->width / 2 : frame->width;
        const int h = plane ? frame->height / 2 : frame->height;
        for (int y = 0; y < h; y++)
            std::memset(frame->data[plane] + (ptrdiff_t)y * frame->linesize[plane], kGrey, w);
    }
}

static void update_title(SDL_Window *window, int strength)
{
    char title[96];
    std::snprintf(title, sizeof(title), "Noise test (640x480, %d fps): strength %d", kFramerate,
                  strength);
    SDL_SetWindowTitle(window, title);
}

int main()
{
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window *window = SDL_CreateWindow("Noise test", SDL_WINDOWPOS_UNDEFINED,
                                          SDL_WINDOWPOS_UNDEFINED, kWidth, kHeight,
                                          SDL_WINDOW_RESIZABLE);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, -1, 0) : nullptr;
    SDL_Texture *texture = renderer
        ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING,
                            kWidth, kHeight)
        : nullptr;
    if (!texture) {
        std::fprintf(stderr, "Could not create window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_RenderSetLogicalSize(renderer, kWidth, kHeight);

    /* A YUV 4:2:0 frame, the format the player's decoder produces. */
    AVFrame *frame = av_frame_alloc();
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width = kWidth;
    frame->height = kHeight;
    if (av_frame_get_buffer(frame, 0) < 0) {
        std::fprintf(stderr, "Could not allocate the frame.\n");
        return 1;
    }

    /* Enabled here: in the player it is still off. */
    NoiseFilter noise(kStartStrength);
    noise.set_enabled(true);
    update_title(window, noise.strength());

    const Uint32 frame_ms = 1000 / kFramerate;
    Uint32 next_frame = SDL_GetTicks();
    uint64_t frames = 0;
    bool quit = false;

    while (!quit) {
        /* Handle input until it is time for the next frame. */
        SDL_Event ev;
        int wait_ms = (int)(next_frame - SDL_GetTicks());
        while (SDL_WaitEventTimeout(&ev, wait_ms > 0 ? wait_ms : 0)) {
            if (ev.type == SDL_QUIT) {
                quit = true;
            } else if (ev.type == SDL_KEYDOWN) {
                switch (ev.key.keysym.sym) {
                case SDLK_ESCAPE:
                case SDLK_q:
                    quit = true;
                    break;
                case SDLK_UP:
                    noise.set_strength(noise.strength() + kStrengthStep);
                    update_title(window, noise.strength());
                    break;
                case SDLK_DOWN:
                    noise.set_strength(noise.strength() - kStrengthStep);
                    update_title(window, noise.strength());
                    break;
                default:
                    break;
                }
            }
            wait_ms = (int)(next_frame - SDL_GetTicks());
            if (quit || wait_ms <= 0)
                break;
        }
        if (quit)
            break;

        /* One video frame: grey picture + new noise, then show it. */
        fill_grey(frame);
        if (!noise.apply(frame)) {
            std::fprintf(stderr, "Could not add noise to the frame.\n");
            break;
        }
        SDL_UpdateYUVTexture(texture, nullptr, frame->data[0], frame->linesize[0],
                             frame->data[1], frame->linesize[1], frame->data[2],
                             frame->linesize[2]);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        SDL_RenderCopy(renderer, texture, nullptr, nullptr);
        SDL_RenderPresent(renderer);
        frames++;

        next_frame += frame_ms;
        if ((int)(SDL_GetTicks() - next_frame) > 100)
            next_frame = SDL_GetTicks(); /* fell far behind: don't try to catch up */
    }

    std::fprintf(stderr, "Frames shown: %llu\n", (unsigned long long)frames);
    av_frame_free(&frame);
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
