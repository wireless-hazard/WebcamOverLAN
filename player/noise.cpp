#include "noise.hpp"

extern "C" {
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <random>

NoiseFilter::NoiseFilter(int strength)
{
    set_strength(strength);
    state_ = std::random_device{}() | 1; /* xorshift needs a non-zero state */
}

void NoiseFilter::set_strength(int strength) { strength_ = std::clamp(strength, 0, 255); }

/* xorshift32: a very fast generator, good enough for visual noise. It is
 * called once per pixel, about 9 million times a second at 640x480, 30 fps. */
uint32_t NoiseFilter::next_random()
{
    state_ ^= state_ << 13;
    state_ ^= state_ >> 17;
    state_ ^= state_ << 5;
    return state_;
}

bool NoiseFilter::apply(AVFrame *frame)
{
    if (!enabled_ || strength_ == 0)
        return true;
    if (frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P)
        return false;

    /* The decoder may still use this frame's memory as a reference for the
     * next frames. If it does, this makes a private copy first. */
    if (av_frame_make_writable(frame) < 0)
        return false;

    const uint32_t range = 2 * strength_ + 1;
    for (int y = 0; y < frame->height; y++) {
        uint8_t *row = frame->data[0] + (ptrdiff_t)y * frame->linesize[0];
        for (int x = 0; x < frame->width; x++) {
            int value = row[x] + (int)(next_random() % range) - strength_;
            row[x] = (uint8_t)std::clamp(value, 0, 255);
        }
    }
    return true;
}
