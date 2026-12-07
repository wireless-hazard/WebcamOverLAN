/*
 * Low-latency network video player.
 *
 * C++ equivalent of:
 *   ffplay -fflags nobuffer -flags low_delay -framedrop \
 *          -probesize 32 -analyzeduration 0 -f h264 udp://0.0.0.0:5000
 *
 * It listens for the raw H.264 stream that sender.cpp sends over UDP. Other
 * FFmpeg URLs work too, e.g. tcp://host:port to connect to a TCP sender.
 *
 * StreamDecoder (decoder.cpp) receives and decodes the stream with FFmpeg on a
 * background thread. This file is the display side: an SDL2 window that shows
 * the newest decoded frame as soon as it is ready.
 * Each frame can get random noise (noise.cpp, off unless --noise is given)
 * before it is shown, and an overlay (overlay.cpp: a red dot in the middle
 * and/or the date and time, off unless --overlay is given) is drawn on top.
 * Only the video stream is played (a webcam stream has no audio).
 *
 * Usage: ./player [--noise[=STRENGTH]] [--overlay[=LIST] | --no-overlay] [url]
 *   url                 default: udp://0.0.0.0:5000 (UDP port 5000, any
 *                       network interface)
 *   --noise[=STRENGTH]  add random noise to the video; STRENGTH is the largest
 *                       brightness change, 0 to 255 (default 20)
 *   --overlay[=LIST]    show an overlay. LIST is a comma-separated list of
 *                       dot (red dot in the middle) and datetime (date and
 *                       time in the top-left corner). Without LIST: dot
 *   --no-overlay        no overlay (the default)
 * Keys:  Up / Down to change the noise strength (with --noise),
 *        q / Esc to quit.
 */

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "decoder.hpp"
#include "noise.hpp"
#include "overlay.hpp"

constexpr const char *kDefaultUrl = "udp://0.0.0.0:5000";
constexpr int kDefaultNoiseStrength = 20;
constexpr int kNoiseStrengthStep = 5; /* change per Up / Down key press */

struct Options {
    std::string url = kDefaultUrl;
    bool help = false;
    bool noise = false;
    int noise_strength = kDefaultNoiseStrength;
    std::vector<OverlayKind> overlays; /* empty: no overlay */
};

static void print_usage(const char *program)
{
    std::fprintf(stderr,
                 "Usage: %s [--noise[=STRENGTH]] [--overlay[=LIST] | --no-overlay] [url]\n"
                 "  url                 stream to play (default: %s)\n"
                 "  --noise[=STRENGTH]  add random noise to the video. STRENGTH is the largest\n"
                 "                      brightness change, 0 to 255 (default %d)\n"
                 "  --overlay[=LIST]    draw an overlay on the video. LIST is a comma-separated\n"
                 "                      list of: %s (default: dot)\n"
                 "                        dot       a red dot in the middle\n"
                 "                        datetime  the date and time in the top-left corner\n"
                 "  --no-overlay        no overlay (default)\n"
                 "  -h, --help          show this help\n"
                 "Keys: Up / Down change the noise strength (with --noise), q / Esc quit.\n",
                 program, kDefaultUrl, kDefaultNoiseStrength, kOverlayKindNames);
}

/* Returns false if the arguments are invalid. */
static bool parse_args(int argc, char *argv[], Options &opts)
{
    bool have_url = false;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (std::strcmp(arg, "-h") == 0 || std::strcmp(arg, "--help") == 0) {
            opts.help = true;
        } else if (std::strcmp(arg, "--noise") == 0) {
            opts.noise = true;
        } else if (std::strcmp(arg, "--overlay") == 0) {
            opts.overlays = { OverlayKind::Dot }; /* the last overlay option wins */
        } else if (std::strncmp(arg, "--overlay=", 10) == 0) {
            std::string bad;
            if (!parse_overlay_list(arg + 10, opts.overlays, bad)) {
                std::fprintf(stderr, "Unknown overlay '%s': choose from %s.\n", bad.c_str(),
                             kOverlayKindNames);
                return false;
            }
        } else if (std::strcmp(arg, "--no-overlay") == 0) {
            opts.overlays.clear();
        } else if (std::strncmp(arg, "--noise=", 8) == 0) {
            const char *value = arg + 8;
            char *end = nullptr;
            errno = 0;
            long strength = std::strtol(value, &end, 10);
            if (*value == '\0' || *end != '\0' || errno != 0 || strength < 0 || strength > 255) {
                std::fprintf(stderr, "Invalid noise strength '%s': use a number from 0 to 255.\n",
                             value);
                return false;
            }
            opts.noise = true;
            opts.noise_strength = (int)strength;
        } else if (arg[0] == '-') {
            std::fprintf(stderr, "Unknown option '%s'.\n", arg);
            return false;
        } else if (!have_url) {
            opts.url = arg;
            have_url = true;
        } else {
            std::fprintf(stderr, "Only one URL can be given.\n");
            return false;
        }
    }
    return true;
}

/* The window title shows the URL, plus the noise strength when noise is on. */
static void update_title(SDL_Window *window, const std::string &url, const NoiseFilter &noise)
{
    std::string title = url;
    if (noise.enabled())
        title += "  |  noise " + std::to_string(noise.strength()) + " (Up/Down to change)";
    SDL_SetWindowTitle(window, title.c_str());
}

int main(int argc, char *argv[])
{
    Options opts;
    if (!parse_args(argc, argv, opts) || opts.help) {
        print_usage(argv[0]);
        return opts.help ? 0 : 1;
    }
    const std::string &url = opts.url;

    /* sender.cpp sends raw H.264 over UDP. A UDP receiver usually joins in the
     * middle of the stream, where the format cannot be detected reliably, so
     * it is given (ffplay's -f h264). Other URLs are detected as before. */
    const bool udp = url.rfind("udp://", 0) == 0;
    if (udp)
        std::fprintf(stderr, "Listening for the stream on %s ...\n", url.c_str());

    StreamDecoder decoder;
    if (!decoder.open(url, udp ? "h264" : ""))
        return 1;

    /* ---- Video output ---- */
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    /* The window is shown once the first frame tells us the video size. */
    SDL_Window *window = SDL_CreateWindow(url.c_str(), SDL_WINDOWPOS_UNDEFINED,
                                          SDL_WINDOWPOS_UNDEFINED, 640, 480,
                                          SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
    SDL_Renderer *renderer = window
        ? SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED)
        : nullptr;
    if (!renderer && window)
        renderer = SDL_CreateRenderer(window, -1, 0); /* software fallback */
    if (!renderer) {
        std::fprintf(stderr, "Could not create window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);

    /* ---- Effects ---- */
    /* Overlay drawn on top of the video, with the elements chosen with
     * --overlay. Off unless --overlay is given. */
    Overlay overlay;
    for (OverlayKind kind : opts.overlays)
        overlay.add(kind);
    overlay.set_enabled(!opts.overlays.empty());

    /* Random noise added to each frame's pixels: only with --noise. */
    NoiseFilter noise(opts.noise_strength);
    noise.set_enabled(opts.noise);
    if (noise.enabled())
        std::fprintf(stderr, "Noise on, strength %d (Up/Down to change).\n", noise.strength());
    update_title(window, url, noise);

    /* The decoder thread wakes this thread up with an SDL event when a new
     * frame is ready (SDL_PushEvent is thread-safe). */
    const Uint32 wake_event = SDL_RegisterEvents(1);
    decoder.start([wake_event]() {
        SDL_Event ev{};
        ev.type = wake_event;
        SDL_PushEvent(&ev);
    });

    AVFrame *shown = av_frame_alloc();
    AVFrame *yuv = av_frame_alloc(); /* used only when the decoder output isn't YUV420P */
    SwsContext *sws = nullptr;
    SDL_Texture *texture = nullptr;
    int tex_w = 0, tex_h = 0;
    uint64_t frames_shown = 0;

    auto present = [&]() {
        SDL_RenderClear(renderer);
        if (texture) {
            SDL_RenderCopy(renderer, texture, nullptr, nullptr);
            overlay.draw(renderer, tex_w, tex_h); /* on top of the video */
        }
        SDL_RenderPresent(renderer);
    };

    /* ---- Display loop ---- */
    bool quit = false;
    SDL_Event ev;
    while (!quit && SDL_WaitEvent(&ev)) {
        if (ev.type == SDL_QUIT) {
            quit = true;
        } else if (ev.type == SDL_KEYDOWN &&
                   (ev.key.keysym.sym == SDLK_ESCAPE || ev.key.keysym.sym == SDLK_q)) {
            quit = true;
        } else if (ev.type == SDL_KEYDOWN &&
                   (ev.key.keysym.sym == SDLK_UP || ev.key.keysym.sym == SDLK_DOWN)) {
            /* Noise strength: takes effect from the next frame. */
            if (!noise.enabled()) {
                std::fprintf(stderr, "Noise is off: start the player with --noise to use it.\n");
                continue;
            }
            const int step = ev.key.keysym.sym == SDLK_UP ? kNoiseStrengthStep
                                                          : -kNoiseStrengthStep;
            noise.set_strength(noise.strength() + step);
            update_title(window, url, noise);
            std::fprintf(stderr, "Noise strength: %d\n", noise.strength());
        } else if (ev.type == SDL_WINDOWEVENT) {
            present(); /* redraw after resize / expose */
        } else if (ev.type == wake_event) {
            if (!decoder.take_latest_frame(shown))
                continue;

            const int w = shown->width, h = shown->height;
            if (!texture || w != tex_w || h != tex_h) {
                if (texture)
                    SDL_DestroyTexture(texture);
                texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_IYUV,
                                            SDL_TEXTUREACCESS_STREAMING, w, h);
                if (!texture) {
                    std::fprintf(stderr, "SDL_CreateTexture failed: %s\n", SDL_GetError());
                    break;
                }
                if (tex_w == 0) { /* first frame: size the window to the video */
                    SDL_SetWindowSize(window, w, h);
                    SDL_ShowWindow(window);
                }
                SDL_RenderSetLogicalSize(renderer, w, h); /* keep aspect ratio */
                tex_w = w;
                tex_h = h;

                av_frame_unref(yuv);
                yuv->format = AV_PIX_FMT_YUV420P;
                yuv->width = w;
                yuv->height = h;
                av_frame_get_buffer(yuv, 0);
            }

            AVFrame *src = shown;
            const bool direct = (shown->format == AV_PIX_FMT_YUV420P ||
                                 shown->format == AV_PIX_FMT_YUVJ420P) &&
                                shown->linesize[0] > 0;
            if (!direct) {
                sws = sws_getCachedContext(sws, w, h, (AVPixelFormat)shown->format,
                                           w, h, AV_PIX_FMT_YUV420P, SWS_BICUBIC,
                                           nullptr, nullptr, nullptr);
                if (!sws) {
                    std::fprintf(stderr, "Unsupported pixel format %s\n",
                                 av_get_pix_fmt_name((AVPixelFormat)shown->format));
                    break;
                }
                sws_scale(sws, shown->data, shown->linesize, 0, h, yuv->data, yuv->linesize);
                src = yuv;
            }
            if (!noise.apply(src))
                std::fprintf(stderr, "Could not add noise to the frame.\n");
            SDL_UpdateYUVTexture(texture, nullptr,
                                 src->data[0], src->linesize[0],
                                 src->data[1], src->linesize[1],
                                 src->data[2], src->linesize[2]);
            av_frame_unref(shown);
            present();
            frames_shown++;
        }
    }

    /* ---- Cleanup ---- */
    decoder.stop(); /* also aborts a network read that is waiting for data */
    std::fprintf(stderr, "Frames shown: %llu, dropped to keep latency low: %llu\n",
                 (unsigned long long)frames_shown,
                 (unsigned long long)decoder.dropped_frames());

    sws_freeContext(sws);
    av_frame_free(&yuv);
    av_frame_free(&shown);
    if (texture)
        SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
