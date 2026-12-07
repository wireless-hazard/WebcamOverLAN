/*
 * Network stream receiver and decoder for the low-latency player.
 *
 * Opens the stream with the settings of:
 *   ffplay -fflags nobuffer -flags low_delay -framedrop \
 *          -probesize 32 -analyzeduration 0 [-f FORMAT] <url>
 * and decodes its video on a background thread. The URL can be any FFmpeg
 * input, e.g. udp://0.0.0.0:5000 (listen for UDP) or tcp://host:port.
 *
 * Only the newest decoded frame is kept: a frame the display has not taken yet
 * is replaced by the next one instead of queued. This keeps latency low and
 * plays the role of ffplay's -framedrop.
 */
#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

class StreamDecoder {
public:
    StreamDecoder();
    ~StreamDecoder();

    StreamDecoder(const StreamDecoder &) = delete;
    StreamDecoder &operator=(const StreamDecoder &) = delete;

    /* Opens the URL, detects the stream and opens the video decoder. Blocks
     * until the first data has arrived. format forces the input format, like
     * ffplay's -f (e.g. "h264"); empty means detect it from the data.
     * On failure, prints the reason and returns false. */
    bool open(const std::string &url, const std::string &format = "");

    /* Starts decoding on a background thread. on_new_frame is called from that
     * thread when a new frame is ready to take; it is not called again until
     * that frame has been taken with take_latest_frame(). */
    void start(std::function<void()> on_new_frame);

    /* Stops the background thread, aborting a network read that is waiting
     * for data. Safe to call more than once. */
    void stop();

    /* Moves the newest decoded frame into dst. Returns false if no frame has
     * arrived since the last call. */
    bool take_latest_frame(AVFrame *dst);

    /* Number of frames replaced before they were taken. */
    uint64_t dropped_frames();

private:
    static int interrupt_cb(void *opaque);
    void run();

    AVFormatContext *fmt_ = nullptr;
    AVCodecContext *dec_ = nullptr;
    int video_idx_ = -1;

    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::function<void()> on_new_frame_;

    /* The latest-frame mailbox, shared with the display thread. */
    std::mutex mutex_;
    AVFrame *latest_ = nullptr;
    bool fresh_ = false;
    uint64_t dropped_ = 0;
};
