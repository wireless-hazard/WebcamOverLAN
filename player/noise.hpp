/*
 * Random noise added to the video frames, like the grain of a poor camera.
 *
 * Unlike the overlay, the noise changes the pixels of the frame itself: each
 * pixel's brightness (the Y plane of a YUV 4:2:0 frame) is shifted by a
 * random amount between -strength and +strength. Colour is left unchanged.
 *
 * The filter starts disabled. Call set_enabled(true) to turn it on.
 */
#pragma once

extern "C" {
#include <libavutil/frame.h>
}

#include <cstdint>

class NoiseFilter {
public:
    /* strength is the largest brightness change, from 0 (none) to 255. */
    explicit NoiseFilter(int strength = 20);

    void set_enabled(bool enabled) { enabled_ = enabled; }
    bool enabled() const { return enabled_; }

    void set_strength(int strength);
    int strength() const { return strength_; }

    /* Adds noise to a YUV420P or YUVJ420P frame, if the filter is enabled.
     * A frame whose data is shared with the decoder is copied first, so the
     * decoder's reference frames are never changed. Returns false if the
     * frame's format is not supported or the copy fails. */
    bool apply(AVFrame *frame);

private:
    uint32_t next_random();

    bool enabled_ = false;
    int strength_;
    uint32_t state_; /* xorshift32 state, never 0 */
};
