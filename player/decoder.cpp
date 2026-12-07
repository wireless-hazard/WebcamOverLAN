#include "decoder.hpp"

#include <cstdio>

static std::string av_err(int err)
{
    char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(err, buf, sizeof(buf));
    return buf;
}

StreamDecoder::StreamDecoder()
{
    avformat_network_init();
    latest_ = av_frame_alloc();
}

StreamDecoder::~StreamDecoder()
{
    stop();
    av_frame_free(&latest_);
    avcodec_free_context(&dec_);
    avformat_close_input(&fmt_);
    avformat_network_deinit();
}

/* Called by libavformat while it waits for data. Returning 1 aborts the wait,
 * so a blocking read ends as soon as stop() is called. */
int StreamDecoder::interrupt_cb(void *opaque)
{
    return static_cast<StreamDecoder *>(opaque)->quit_.load() ? 1 : 0;
}

bool StreamDecoder::open(const std::string &url, const std::string &format)
{
    /* ---- Open the input: -fflags nobuffer -probesize 32 -analyzeduration 0 ---- */
    fmt_ = avformat_alloc_context();
    fmt_->interrupt_callback.callback = interrupt_cb;
    fmt_->interrupt_callback.opaque = this;

    AVDictionary *fmt_opts = nullptr;
    av_dict_set(&fmt_opts, "fflags", "nobuffer", 0);
    av_dict_set(&fmt_opts, "probesize", "32", 0);
    av_dict_set(&fmt_opts, "analyzeduration", "0", 0);
    if (url.rfind("udp://", 0) == 0) {
        /* A burst bigger than FFmpeg's UDP receive buffer then loses data,
         * like any UDP loss, instead of stopping the stream with an error. */
        av_dict_set(&fmt_opts, "overrun_nonfatal", "1", 0);
    }

    /* -f FORMAT: skip format detection. */
    const AVInputFormat *input_format = nullptr;
    if (!format.empty()) {
        input_format = av_find_input_format(format.c_str());
        if (!input_format) {
            std::fprintf(stderr, "Unknown input format '%s'.\n", format.c_str());
            av_dict_free(&fmt_opts);
            return false;
        }
    }

    std::fprintf(stderr, "Opening %s ...\n", url.c_str());
    int ret = avformat_open_input(&fmt_, url.c_str(),
                                  const_cast<AVInputFormat *>(input_format), &fmt_opts);
    av_dict_free(&fmt_opts);
    if (ret < 0) {
        std::fprintf(stderr, "%s: %s\n", url.c_str(), av_err(ret).c_str());
        return false; /* avformat_open_input has freed fmt_ */
    }

    ret = avformat_find_stream_info(fmt_, nullptr);
    if (ret < 0) {
        std::fprintf(stderr, "Could not find stream info: %s\n", av_err(ret).c_str());
        return false;
    }
    av_dump_format(fmt_, 0, url.c_str(), 0);

    video_idx_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video_idx_ < 0) {
        std::fprintf(stderr, "No video stream found.\n");
        return false;
    }
    AVStream *stream = fmt_->streams[video_idx_];

    /* ---- Open the decoder: -flags low_delay ---- */
    const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) {
        std::fprintf(stderr, "No decoder for codec %s.\n",
                     avcodec_get_name(stream->codecpar->codec_id));
        return false;
    }
    dec_ = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(dec_, stream->codecpar);
    dec_->pkt_timebase = stream->time_base;

    AVDictionary *dec_opts = nullptr;
    av_dict_set(&dec_opts, "flags", "low_delay", 0);
    /* Same as ffplay. With low_delay set, libavcodec uses slice threading only,
     * so this does not add the extra frames of delay frame threading would. */
    av_dict_set(&dec_opts, "threads", "auto", 0);
    ret = avcodec_open2(dec_, codec, &dec_opts);
    av_dict_free(&dec_opts);
    if (ret < 0) {
        std::fprintf(stderr, "Could not open decoder: %s\n", av_err(ret).c_str());
        return false;
    }
    return true;
}

void StreamDecoder::start(std::function<void()> on_new_frame)
{
    on_new_frame_ = std::move(on_new_frame);
    quit_ = false;
    thread_ = std::thread(&StreamDecoder::run, this);
}

void StreamDecoder::stop()
{
    quit_ = true;
    if (thread_.joinable())
        thread_.join();
}

bool StreamDecoder::take_latest_frame(AVFrame *dst)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!fresh_)
        return false;
    av_frame_unref(dst);
    av_frame_move_ref(dst, latest_);
    fresh_ = false;
    return true;
}

uint64_t StreamDecoder::dropped_frames()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return dropped_;
}

/* The decoder thread: read a packet, decode it, publish the frames. */
void StreamDecoder::run()
{
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    bool eof = false;

    while (!quit_ && !eof) {
        int ret = av_read_frame(fmt_, pkt);
        if (ret < 0) {
            if (!quit_) {
                if (ret == AVERROR_EOF || (fmt_->pb && avio_feof(fmt_->pb)))
                    std::fprintf(stderr, "Stream ended.\n");
                else
                    std::fprintf(stderr, "Read error: %s\n", av_err(ret).c_str());
            }
            eof = true;
            avcodec_send_packet(dec_, nullptr); /* flush the decoder */
        } else if (pkt->stream_index != video_idx_) {
            av_packet_unref(pkt);
            continue;
        } else {
            ret = avcodec_send_packet(dec_, pkt);
            av_packet_unref(pkt);
            if (ret < 0 && ret != AVERROR(EAGAIN)) {
                /* Corrupt packet (e.g. joined mid-stream): skip it and go on. */
                std::fprintf(stderr, "Decode error: %s\n", av_err(ret).c_str());
                continue;
            }
        }

        while (avcodec_receive_frame(dec_, frame) >= 0) {
            bool notify;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (fresh_)
                    dropped_++; /* the display never took the previous frame */
                av_frame_unref(latest_);
                av_frame_move_ref(latest_, frame);
                notify = !fresh_;
                fresh_ = true;
            }
            if (notify && on_new_frame_)
                on_new_frame_();
        }
    }

    av_frame_free(&frame);
    av_packet_free(&pkt);
}
