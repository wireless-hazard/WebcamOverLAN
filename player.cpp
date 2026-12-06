/*
 * Low-latency network video player.
 *
 * C++ equivalent of:
 *   ffplay -fflags nobuffer -flags low_delay -framedrop \
 *          -probesize 32 -analyzeduration 0 tcp://192.168.92.110:5000
 *
 * Uses FFmpeg (libavformat/libavcodec/libswscale) to receive and decode the
 * stream and SDL2 to display it, the same libraries ffplay is built on.
 * Only the video stream is played (a webcam stream has no audio).
 *
 * Usage: ./player [url]      (default: tcp://192.168.92.110:5000)
 * Keys:  q / Esc to quit.
 */

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

static std::atomic<bool> g_quit{false};

/* Lets a blocking network read return as soon as the user closes the window. */
static int interrupt_cb(void *) { return g_quit.load() ? 1 : 0; }

static std::string av_err(int err)
{
    char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(err, buf, sizeof(buf));
    return buf;
}

/*
 * Single-slot "mailbox" between the decoder thread and the display thread.
 * The decoder always overwrites it with the newest frame, so any frame the
 * display has not shown yet is dropped instead of queued: this is what keeps
 * latency low and plays the role of ffplay's -framedrop.
 */
struct LatestFrame {
    std::mutex mutex;
    AVFrame *frame = nullptr;
    bool fresh = false;
    uint64_t dropped = 0;
};

static void decode_thread(AVFormatContext *fmt, AVCodecContext *dec, int video_idx,
                          LatestFrame *latest, Uint32 wake_event)
{
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    bool eof = false;

    while (!g_quit && !eof) {
        int ret = av_read_frame(fmt, pkt);
        if (ret < 0) {
            if (!g_quit) {
                if (ret == AVERROR_EOF || (fmt->pb && avio_feof(fmt->pb)))
                    std::fprintf(stderr, "Stream ended.\n");
                else
                    std::fprintf(stderr, "Read error: %s\n", av_err(ret).c_str());
            }
            eof = true;
            avcodec_send_packet(dec, nullptr); /* flush the decoder */
        } else if (pkt->stream_index != video_idx) {
            av_packet_unref(pkt);
            continue;
        } else {
            ret = avcodec_send_packet(dec, pkt);
            av_packet_unref(pkt);
            if (ret < 0 && ret != AVERROR(EAGAIN)) {
                /* Corrupt packet (e.g. joined mid-stream): skip it and go on. */
                std::fprintf(stderr, "Decode error: %s\n", av_err(ret).c_str());
                continue;
            }
        }

        while (avcodec_receive_frame(dec, frame) >= 0) {
            bool notify;
            {
                std::lock_guard<std::mutex> lock(latest->mutex);
                if (latest->fresh)
                    latest->dropped++;
                av_frame_unref(latest->frame);
                av_frame_move_ref(latest->frame, frame);
                notify = !latest->fresh;
                latest->fresh = true;
            }
            if (notify) {
                SDL_Event ev{};
                ev.type = wake_event;
                SDL_PushEvent(&ev);
            }
        }
    }

    av_frame_free(&frame);
    av_packet_free(&pkt);
}

int main(int argc, char *argv[])
{
    const std::string url = argc > 1 ? argv[1] : "tcp://192.168.92.110:5000";

    avformat_network_init();

    /* ---- Open the input: -fflags nobuffer -probesize 32 -analyzeduration 0 ---- */
    AVFormatContext *fmt = avformat_alloc_context();
    fmt->interrupt_callback.callback = interrupt_cb;

    AVDictionary *fmt_opts = nullptr;
    av_dict_set(&fmt_opts, "fflags", "nobuffer", 0);
    av_dict_set(&fmt_opts, "probesize", "32", 0);
    av_dict_set(&fmt_opts, "analyzeduration", "0", 0);

    std::fprintf(stderr, "Connecting to %s ...\n", url.c_str());
    int ret = avformat_open_input(&fmt, url.c_str(), nullptr, &fmt_opts);
    av_dict_free(&fmt_opts);
    if (ret < 0) {
        std::fprintf(stderr, "%s: %s\n", url.c_str(), av_err(ret).c_str());
        return 1;
    }

    ret = avformat_find_stream_info(fmt, nullptr);
    if (ret < 0) {
        std::fprintf(stderr, "Could not find stream info: %s\n", av_err(ret).c_str());
        avformat_close_input(&fmt);
        return 1;
    }
    av_dump_format(fmt, 0, url.c_str(), 0);

    int video_idx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video_idx < 0) {
        std::fprintf(stderr, "No video stream found.\n");
        avformat_close_input(&fmt);
        return 1;
    }
    AVStream *stream = fmt->streams[video_idx];

    /* ---- Open the decoder: -flags low_delay ---- */
    const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) {
        std::fprintf(stderr, "No decoder for codec %s.\n",
                     avcodec_get_name(stream->codecpar->codec_id));
        avformat_close_input(&fmt);
        return 1;
    }
    AVCodecContext *dec = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(dec, stream->codecpar);
    dec->pkt_timebase = stream->time_base;

    AVDictionary *dec_opts = nullptr;
    av_dict_set(&dec_opts, "flags", "low_delay", 0);
    /* Same as ffplay. With low_delay set, libavcodec uses slice threading only,
     * so this does not add the extra frames of delay frame threading would. */
    av_dict_set(&dec_opts, "threads", "auto", 0);
    ret = avcodec_open2(dec, codec, &dec_opts);
    av_dict_free(&dec_opts);
    if (ret < 0) {
        std::fprintf(stderr, "Could not open decoder: %s\n", av_err(ret).c_str());
        avcodec_free_context(&dec);
        avformat_close_input(&fmt);
        return 1;
    }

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
        return 1;
    }
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);

    const Uint32 wake_event = SDL_RegisterEvents(1);

    LatestFrame latest;
    latest.frame = av_frame_alloc();
    std::thread decoder(decode_thread, fmt, dec, video_idx, &latest, wake_event);

    AVFrame *shown = av_frame_alloc();
    AVFrame *yuv = av_frame_alloc(); /* used only when the decoder output isn't YUV420P */
    SwsContext *sws = nullptr;
    SDL_Texture *texture = nullptr;
    int tex_w = 0, tex_h = 0;
    uint64_t frames_shown = 0;

    auto present = [&]() {
        SDL_RenderClear(renderer);
        if (texture)
            SDL_RenderCopy(renderer, texture, nullptr, nullptr);
        SDL_RenderPresent(renderer);
    };

    SDL_Event ev;
    while (!g_quit && SDL_WaitEvent(&ev)) {
        if (ev.type == SDL_QUIT) {
            g_quit = true;
        } else if (ev.type == SDL_KEYDOWN &&
                   (ev.key.keysym.sym == SDLK_ESCAPE || ev.key.keysym.sym == SDLK_q)) {
            g_quit = true;
        } else if (ev.type == SDL_WINDOWEVENT) {
            present(); /* redraw after resize / expose */
        } else if (ev.type == wake_event) {
            {
                std::lock_guard<std::mutex> lock(latest.mutex);
                if (!latest.fresh)
                    continue;
                av_frame_move_ref(shown, latest.frame);
                latest.fresh = false;
            }

            const int w = shown->width, h = shown->height;
            if (!texture || w != tex_w || h != tex_h) {
                if (texture)
                    SDL_DestroyTexture(texture);
                texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_IYUV,
                                            SDL_TEXTUREACCESS_STREAMING, w, h);
                if (!texture) {
                    std::fprintf(stderr, "SDL_CreateTexture failed: %s\n", SDL_GetError());
                    g_quit = true;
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

            const AVFrame *src = shown;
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
                    g_quit = true;
                    break;
                }
                sws_scale(sws, shown->data, shown->linesize, 0, h, yuv->data, yuv->linesize);
                src = yuv;
            }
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
    g_quit = true; /* also aborts a blocking read through interrupt_cb */
    decoder.join();
    std::fprintf(stderr, "Frames shown: %llu, dropped to keep latency low: %llu\n",
                 (unsigned long long)frames_shown, (unsigned long long)latest.dropped);

    sws_freeContext(sws);
    av_frame_free(&yuv);
    av_frame_free(&shown);
    av_frame_free(&latest.frame);
    if (texture)
        SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    avformat_network_deinit();
    return 0;
}
