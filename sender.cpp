/*
 * Low-latency camera streamer for the Raspberry Pi.
 *
 * C++ equivalent of:
 *   rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 \
 *              --codec h264 --inline --flush --listen -o tcp://0.0.0.0:5000
 *
 * It works the same way rpicam-vid does internally:
 *   camera (libcamera) --dmabuf--> hardware H.264 encoder (V4L2, /dev/video11)
 *          --> raw H.264 over TCP to one client.
 * Camera frames are handed to the encoder by file descriptor, so the CPU never
 * copies image data, which matters on a Pi Zero 2 W.
 *
 * Differences from the rpicam-vid command:
 *   - A keyframe is sent every 30 frames (1 s), so players start quickly.
 *   - When the client disconnects, the program keeps running and waits for
 *     the next client (rpicam-vid exits). A new client gets a keyframe at once.
 *
 * Usage: ./sender            (stop with Ctrl+C)
 */

#include <libcamera/libcamera.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

using namespace libcamera;

/* ---- Settings (from the rpicam-vid command line) ---- */
constexpr unsigned kWidth = 640;       /* --width 640  */
constexpr unsigned kHeight = 480;      /* --height 480 */
constexpr unsigned kFramerate = 30;    /* --framerate 30 */
constexpr uint16_t kPort = 5000;       /* --listen -o tcp://0.0.0.0:5000 */
constexpr int kIntraPeriod = 30;       /* keyframe every N frames */
constexpr int kBitrate = 0;            /* bits/s; 0 keeps the encoder's default */

constexpr const char *kEncoderDevice = "/dev/video11"; /* Pi hardware H.264 encoder */
constexpr unsigned kCameraBuffers = 6;          /* camera frames in flight */
constexpr unsigned kEncodedBuffers = 12;        /* encoder output buffers */
constexpr unsigned kEncodedBufferSize = 512 * 1024;
constexpr int kSendTimeoutSeconds = 5;          /* drop a client that stops reading */

static volatile sig_atomic_t g_quit = 0;
static void on_signal(int) { g_quit = 1; }

static int xioctl(int fd, unsigned long request, void *arg)
{
    int ret;
    do {
        ret = ioctl(fd, request, arg);
    } while (ret < 0 && errno == EINTR);
    return ret;
}

/*
 * Completed camera frames, handed from libcamera's thread to the main loop.
 * The eventfd wakes the main loop's poll() when a frame arrives.
 */
static std::mutex g_completed_mutex;
static std::deque<Request *> g_completed;
static int g_event_fd = -1;

static void on_request_completed(Request *request)
{
    if (request->status() == Request::RequestCancelled)
        return; /* happens while the camera is stopping */
    {
        std::lock_guard<std::mutex> lock(g_completed_mutex);
        g_completed.push_back(request);
    }
    uint64_t one = 1;
    if (write(g_event_fd, &one, sizeof(one)) < 0) {
        /* Only fails if the counter overflows; the frame is still queued. */
    }
}

/*
 * The Raspberry Pi hardware H.264 encoder, driven through the V4L2
 * memory-to-memory API:
 *   OUTPUT queue  = raw frames going in (camera dmabufs, no copy)
 *   CAPTURE queue = H.264 data coming out (buffers mmap'ed into this process)
 */
class Encoder {
public:
    struct Packet {
        const uint8_t *data;
        size_t size;
        bool keyframe;
        unsigned index;
    };

    ~Encoder() { close(); }

    /* Stops the encoder and releases its buffers. */
    void close()
    {
        if (fd_ < 0)
            return;
        int type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        xioctl(fd_, VIDIOC_STREAMOFF, &type);
        type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(fd_, VIDIOC_STREAMOFF, &type);
        for (auto &m : maps_)
            munmap(m.first, m.second);
        maps_.clear();
        ::close(fd_);
        fd_ = -1;
    }

    int fd() const { return fd_; }

    bool open(unsigned width, unsigned height, unsigned stride, unsigned fps)
    {
        fd_ = ::open(kEncoderDevice, O_RDWR | O_NONBLOCK);
        if (fd_ < 0) {
            std::fprintf(stderr, "Cannot open encoder %s: %s\n", kEncoderDevice,
                         std::strerror(errno));
            return false;
        }

        if (kBitrate > 0)
            set_control(V4L2_CID_MPEG_VIDEO_BITRATE, kBitrate, "bitrate");
        set_control(V4L2_CID_MPEG_VIDEO_H264_I_PERIOD, kIntraPeriod, "keyframe period");
        /* --inline: repeat SPS/PPS headers before every keyframe, so a client
         * can start decoding from any keyframe. */
        set_control(V4L2_CID_MPEG_VIDEO_REPEAT_SEQ_HEADER, 1, "inline headers");

        /* Input: YUV 4:2:0 frames, laid out exactly as the camera produces them. */
        v4l2_format fmt = {};
        fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        fmt.fmt.pix_mp.width = width;
        fmt.fmt.pix_mp.height = height;
        fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_YUV420;
        fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
        fmt.fmt.pix_mp.colorspace = V4L2_COLORSPACE_SMPTE170M;
        fmt.fmt.pix_mp.num_planes = 1;
        fmt.fmt.pix_mp.plane_fmt[0].bytesperline = stride;
        if (xioctl(fd_, VIDIOC_S_FMT, &fmt) < 0)
            return fail("set encoder input format");

        /* Output: H.264. */
        fmt = {};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        fmt.fmt.pix_mp.width = width;
        fmt.fmt.pix_mp.height = height;
        fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
        fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
        fmt.fmt.pix_mp.colorspace = V4L2_COLORSPACE_DEFAULT;
        fmt.fmt.pix_mp.num_planes = 1;
        fmt.fmt.pix_mp.plane_fmt[0].sizeimage = kEncodedBufferSize;
        if (xioctl(fd_, VIDIOC_S_FMT, &fmt) < 0)
            return fail("set encoder output format");

        /* Frame rate, used by the encoder's rate control. */
        v4l2_streamparm parm = {};
        parm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        parm.parm.output.timeperframe.numerator = 1;
        parm.parm.output.timeperframe.denominator = fps;
        if (xioctl(fd_, VIDIOC_S_PARM, &parm) < 0)
            return fail("set encoder frame rate");

        /* Input buffers are the camera's own dmabufs: nothing to allocate. */
        v4l2_requestbuffers reqbufs = {};
        reqbufs.count = kCameraBuffers;
        reqbufs.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        reqbufs.memory = V4L2_MEMORY_DMABUF;
        if (xioctl(fd_, VIDIOC_REQBUFS, &reqbufs) < 0)
            return fail("request encoder input buffers");
        input_busy_.assign(reqbufs.count, false);

        /* Output buffers are allocated by the driver and mapped here. */
        reqbufs = {};
        reqbufs.count = kEncodedBuffers;
        reqbufs.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        reqbufs.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd_, VIDIOC_REQBUFS, &reqbufs) < 0)
            return fail("request encoder output buffers");

        for (unsigned i = 0; i < reqbufs.count; i++) {
            v4l2_plane planes[VIDEO_MAX_PLANES] = {};
            v4l2_buffer buf = {};
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            buf.memory = V4L2_MEMORY_MMAP;
            buf.index = i;
            buf.length = 1;
            buf.m.planes = planes;
            if (xioctl(fd_, VIDIOC_QUERYBUF, &buf) < 0)
                return fail("query encoder output buffer");
            void *mem = mmap(nullptr, planes[0].length, PROT_READ | PROT_WRITE, MAP_SHARED,
                             fd_, planes[0].m.mem_offset);
            if (mem == MAP_FAILED)
                return fail("map encoder output buffer");
            maps_.emplace_back(mem, planes[0].length);
            if (!requeue_output(i))
                return false;
        }

        int type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        if (xioctl(fd_, VIDIOC_STREAMON, &type) < 0)
            return fail("start encoder input");
        type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        if (xioctl(fd_, VIDIOC_STREAMON, &type) < 0)
            return fail("start encoder output");
        return true;
    }

    /* Give a camera frame to the encoder. Returns the input slot used, or -1
     * if every slot is busy (the frame is then dropped). */
    int queue_input(int dmabuf_fd, size_t size, int64_t timestamp_us)
    {
        auto it = std::find(input_busy_.begin(), input_busy_.end(), false);
        if (it == input_busy_.end())
            return -1;
        unsigned slot = it - input_busy_.begin();

        v4l2_plane planes[VIDEO_MAX_PLANES] = {};
        v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        buf.memory = V4L2_MEMORY_DMABUF;
        buf.index = slot;
        buf.field = V4L2_FIELD_NONE;
        buf.length = 1;
        buf.timestamp.tv_sec = timestamp_us / 1000000;
        buf.timestamp.tv_usec = timestamp_us % 1000000;
        buf.m.planes = planes;
        planes[0].m.fd = dmabuf_fd;
        planes[0].bytesused = size;
        planes[0].length = size;
        if (xioctl(fd_, VIDIOC_QBUF, &buf) < 0) {
            std::fprintf(stderr, "Encoder rejected a frame: %s\n", std::strerror(errno));
            return -1;
        }
        input_busy_[slot] = true;
        return slot;
    }

    /* Returns the slot of a frame the encoder has finished reading, or -1. */
    int dequeue_input()
    {
        v4l2_plane planes[VIDEO_MAX_PLANES] = {};
        v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        buf.memory = V4L2_MEMORY_DMABUF;
        buf.length = 1;
        buf.m.planes = planes;
        if (xioctl(fd_, VIDIOC_DQBUF, &buf) < 0)
            return -1; /* EAGAIN: nothing finished yet */
        input_busy_[buf.index] = false;
        return buf.index;
    }

    /* Gets the next encoded packet, if one is ready. Give it back with
     * requeue_output() once it has been sent. */
    bool dequeue_output(Packet &packet)
    {
        v4l2_plane planes[VIDEO_MAX_PLANES] = {};
        v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.length = 1;
        buf.m.planes = planes;
        if (xioctl(fd_, VIDIOC_DQBUF, &buf) < 0)
            return false;
        packet.data = static_cast<const uint8_t *>(maps_[buf.index].first);
        packet.size = planes[0].bytesused;
        packet.keyframe = buf.flags & V4L2_BUF_FLAG_KEYFRAME;
        packet.index = buf.index;
        return true;
    }

    bool requeue_output(unsigned index)
    {
        v4l2_plane planes[VIDEO_MAX_PLANES] = {};
        v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = index;
        buf.length = 1;
        buf.m.planes = planes;
        planes[0].length = maps_[index].second;
        if (xioctl(fd_, VIDIOC_QBUF, &buf) < 0)
            return fail("queue encoder output buffer");
        return true;
    }

    /* Makes the next encoded frame a keyframe (used when a client connects). */
    void force_keyframe() { set_control(V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1, "keyframe"); }

private:
    void set_control(uint32_t id, int32_t value, const char *name)
    {
        v4l2_control ctrl = {};
        ctrl.id = id;
        ctrl.value = value;
        if (xioctl(fd_, VIDIOC_S_CTRL, &ctrl) < 0)
            std::fprintf(stderr, "Warning: encoder did not accept %s: %s\n", name,
                         std::strerror(errno));
    }

    bool fail(const char *what)
    {
        std::fprintf(stderr, "Failed to %s: %s\n", what, std::strerror(errno));
        return false;
    }

    int fd_ = -1;
    std::vector<bool> input_busy_;
    std::vector<std::pair<void *, size_t>> maps_;
};

static int open_listen_socket(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY); /* 0.0.0.0 */
    addr.sin_port = htons(port);
    if (bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 || listen(fd, 1) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Sends the whole buffer; false if the client has gone away. */
static bool send_all(int fd, const uint8_t *data, size_t size)
{
    while (size > 0) {
        ssize_t n = send(fd, data, size, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        data += n;
        size -= n;
    }
    return true;
}

int main()
{
    struct sigaction sa = {};
    sa.sa_handler = on_signal; /* no SA_RESTART: lets poll() return at once */
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    g_event_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

    /* ---- Camera ---- */
    auto cm = std::make_unique<CameraManager>();
    if (cm->start() < 0) {
        std::fprintf(stderr, "Failed to start the camera manager.\n");
        return 1;
    }
    if (cm->cameras().empty()) {
        std::fprintf(stderr, "No camera found. Check the ribbon cable and run "
                             "'rpicam-hello --list-cameras'.\n");
        cm->stop();
        return 1;
    }
    std::shared_ptr<Camera> camera = cm->cameras()[0];
    if (camera->acquire() < 0) {
        std::fprintf(stderr, "Camera is busy (is rpicam-vid already running?).\n");
        camera.reset();
        cm->stop();
        return 1;
    }

    std::unique_ptr<CameraConfiguration> config =
        camera->generateConfiguration({ StreamRole::VideoRecording });
    StreamConfiguration &cfg = config->at(0);
    cfg.pixelFormat = formats::YUV420;
    cfg.size = { kWidth, kHeight };
    cfg.bufferCount = kCameraBuffers;
    cfg.colorSpace = ColorSpace::Smpte170m; /* what rpicam-vid uses below 1280x720 */
    if (config->validate() == CameraConfiguration::Invalid) {
        std::fprintf(stderr, "Camera rejected %ux%u YUV420.\n", kWidth, kHeight);
        return 1;
    }
    if (camera->configure(config.get()) < 0) {
        std::fprintf(stderr, "Failed to configure the camera.\n");
        return 1;
    }
    std::fprintf(stderr, "Camera: %s, stride %u\n", cfg.toString().c_str(), cfg.stride);
    Stream *stream = cfg.stream();

    FrameBufferAllocator allocator(camera);
    if (allocator.allocate(stream) < 0) {
        std::fprintf(stderr, "Failed to allocate camera buffers.\n");
        return 1;
    }

    std::vector<std::unique_ptr<Request>> requests;
    for (const std::unique_ptr<FrameBuffer> &buffer : allocator.buffers(stream)) {
        std::unique_ptr<Request> request = camera->createRequest();
        if (!request || request->addBuffer(stream, buffer.get()) < 0) {
            std::fprintf(stderr, "Failed to create a camera request.\n");
            return 1;
        }
        requests.push_back(std::move(request));
    }

    /* ---- Encoder ---- */
    Encoder encoder;
    if (!encoder.open(cfg.size.width, cfg.size.height, cfg.stride, kFramerate))
        return 1;

    /* ---- Network ---- */
    int listen_fd = open_listen_socket(kPort);
    if (listen_fd < 0) {
        std::fprintf(stderr, "Cannot listen on port %u: %s\n", kPort, std::strerror(errno));
        return 1;
    }
    int client_fd = -1;

    /* ---- Start capturing ---- */
    camera->requestCompleted.connect(on_request_completed);

    const int64_t frame_time_us = 1000000 / kFramerate; /* --framerate */
    ControlList controls;
    controls.set(controls::FrameDurationLimits,
                 Span<const int64_t, 2>({ frame_time_us, frame_time_us }));
    if (camera->start(&controls) < 0) {
        std::fprintf(stderr, "Failed to start the camera.\n");
        return 1;
    }
    for (auto &request : requests)
        camera->queueRequest(request.get());

    std::fprintf(stderr, "Waiting for a client on tcp://0.0.0.0:%u ...\n", kPort);

    auto return_to_camera = [&](Request *request) {
        request->reuse(Request::ReuseBuffers);
        camera->queueRequest(request);
    };
    std::vector<Request *> in_encoder(kCameraBuffers, nullptr);

    /* ---- Main loop: camera -> encoder -> network ---- */
    while (!g_quit) {
        pollfd fds[3] = {
            { encoder.fd(), POLLIN | POLLOUT, 0 },
            { g_event_fd, POLLIN, 0 },
            { listen_fd, POLLIN, 0 },
        };
        if (poll(fds, 3, 1000) < 0) {
            if (errno == EINTR)
                continue;
            std::perror("poll");
            break;
        }

        if (fds[1].revents & POLLIN) {
            uint64_t count;
            if (read(g_event_fd, &count, sizeof(count)) < 0) {
                /* EAGAIN: already drained */
            }
        }

        /* 1. New camera frames go to the encoder, by dmabuf fd (no copy). */
        std::deque<Request *> ready;
        {
            std::lock_guard<std::mutex> lock(g_completed_mutex);
            ready.swap(g_completed);
        }
        for (Request *request : ready) {
            FrameBuffer *buffer = request->findBuffer(stream);
            size_t size = 0;
            for (const FrameBuffer::Plane &plane : buffer->planes())
                size = std::max<size_t>(size, plane.offset + plane.length);
            int slot = encoder.queue_input(buffer->planes()[0].fd.get(), size,
                                           buffer->metadata().timestamp / 1000);
            if (slot < 0 || slot >= (int)in_encoder.size()) {
                return_to_camera(request); /* encoder busy: drop this frame */
                continue;
            }
            in_encoder[slot] = request;
        }

        /* 2. Frames the encoder has finished reading go back to the camera. */
        int slot;
        while ((slot = encoder.dequeue_input()) >= 0) {
            if (slot < (int)in_encoder.size() && in_encoder[slot]) {
                return_to_camera(in_encoder[slot]);
                in_encoder[slot] = nullptr;
            }
        }

        /* 3. Encoded H.264 goes to the client as soon as it is ready (--flush).
         *    With no client connected, it is discarded. */
        Encoder::Packet packet;
        while (encoder.dequeue_output(packet)) {
            if (client_fd >= 0 && !send_all(client_fd, packet.data, packet.size)) {
                std::fprintf(stderr, "Client disconnected. Waiting for a new one ...\n");
                close(client_fd);
                client_fd = -1;
            }
            if (!encoder.requeue_output(packet.index)) {
                g_quit = 1;
                break;
            }
        }

        /* 4. New client: accept it if none is connected (one at a time, like rpicam-vid). */
        if (fds[2].revents & POLLIN) {
            sockaddr_in addr = {};
            socklen_t len = sizeof(addr);
            int fd = accept4(listen_fd, reinterpret_cast<sockaddr *>(&addr), &len, SOCK_CLOEXEC);
            if (fd >= 0 && client_fd >= 0) {
                close(fd); /* already streaming to someone */
            } else if (fd >= 0) {
                int one = 1;
                setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                timeval timeout = { kSendTimeoutSeconds, 0 };
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
                client_fd = fd;
                encoder.force_keyframe(); /* so the client can start decoding at once */
                std::fprintf(stderr, "Client connected: %s\n", inet_ntoa(addr.sin_addr));
            }
        }
    }

    /* ---- Cleanup ---- */
    std::fprintf(stderr, "Stopping.\n");
    camera->stop();
    camera->requestCompleted.disconnect(on_request_completed);
    if (client_fd >= 0)
        close(client_fd);
    close(listen_fd);
    encoder.close(); /* before freeing the camera buffers it reads from */
    requests.clear();
    allocator.free(stream);
    camera->release();
    camera.reset();
    cm->stop();
    close(g_event_fd);
    return 0;
}
