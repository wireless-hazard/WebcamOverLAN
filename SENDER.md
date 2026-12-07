# How `sender.cpp` works

`sender.cpp` streams the Raspberry Pi camera over the network with very little delay. It does the same job as this command:

```
rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 --codec h264 --inline --flush --listen -o tcp://0.0.0.0:5000
```

It is written for a **Raspberry Pi Zero 2 W** running Raspberry Pi OS Bookworm with a Pi camera such as the OV5647. On the other end, the [player](PLAYER.md) in `player/` shows the video.

It uses three pieces of the Pi's software and hardware:

| Part | Used for |
|---|---|
| **libcamera** | Controlling the camera and receiving its frames (the same library `rpicam-vid` uses) |
| **Hardware H.264 encoder** (`/dev/video11`) | Compressing frames to H.264 on the Pi's GPU instead of the CPU, through the Linux V4L2 API |
| **TCP sockets** | Sending the compressed video to the player |

Build and run instructions are in the [README](README.md#raspberry-pi-camera-sender).

## The big picture

```mermaid
flowchart LR
    subgraph Pi["Raspberry Pi Zero 2 W: sender.cpp"]
        direction LR
        CAM["Camera<br/>(libcamera)"] -- "raw YUV frames<br/>(shared memory, no copy)" --> ENC["Hardware H.264<br/>encoder<br/>/dev/video11"]
        ENC -- "H.264 packets" --> NET["TCP server<br/>port 5000"]
    end

    subgraph PC["Receiving computer"]
        PLAYER["player/<br/>or ffplay"]
    end

    NET -- "raw H.264 over TCP" --> PLAYER
    PLAYER -. "connects to" .-> NET
```

The stream is a **raw H.264 byte stream**: just the encoded video, with no container format around it and no audio. `rpicam-vid` sends the same format, so anything that played the `rpicam-vid` stream plays this one too.

## How the command-line options map to the code

`rpicam-vid` takes its settings from the command line. `sender.cpp` has them as constants at the top of the file:

| `rpicam-vid` option | In `sender.cpp` | What it does |
|---|---|---|
| `--width 640 --height 480` | `kWidth`, `kHeight` | Frame size requested from the camera |
| `--framerate 30` | `kFramerate` | Sets the camera's frame duration to 1/30 s, and tells the encoder the frame rate |
| `--codec h264` | The `Encoder` class | Uses the Pi's hardware H.264 encoder |
| `--inline` | `V4L2_CID_MPEG_VIDEO_REPEAT_SEQ_HEADER` | Repeats the stream headers (SPS/PPS) with every keyframe, so a player can start decoding from any keyframe |
| `--flush` | `send_all()` right after each packet | Each encoded frame is sent as soon as it is ready, without collecting several first |
| `--listen -o tcp://0.0.0.0:5000` | `kPort`, `open_listen_socket()` | Waits for a client on port 5000, on all network interfaces |
| `-t 0` | The main loop runs until `Ctrl+C` | No time limit |
| `--nopreview` | (nothing) | No preview window is ever created |

Two settings have no matching option in the command:

| Setting | Value | Why |
|---|---|---|
| `kIntraPeriod` | 30 | A keyframe every 30 frames (1 second). The player can only start showing video at a keyframe, so this keeps the wait after connecting short. |
| `kBitrate` | 0 | 0 leaves the encoder's default bitrate. Set it, for example to `2000000` for 2 Mbit/s, to limit bandwidth on a weak Wi-Fi link. |

## Startup

```mermaid
flowchart TD
    A["Install Ctrl+C / SIGTERM handler,<br/>create the wake-up eventfd"] --> B["Start the libcamera CameraManager"]
    B --> C["Take the first camera<br/>and acquire it"]
    C --> D["Configure: 640x480, YUV 4:2:0,<br/>6 buffers, SMPTE 170M colours"]
    D --> E["Allocate 6 frame buffers,<br/>one capture request per buffer"]
    E --> F["Open and set up the encoder<br/>/dev/video11"]
    F --> G["Listen on TCP port 5000"]
    G --> H["Start the camera at 30 fps,<br/>queue all 6 requests"]
    H --> I["Enter the main loop"]

    B -. "fails" .-> X[Print error and exit]
    C -. "no camera / camera busy" .-> X
    D -. "format rejected" .-> X
    F -. "cannot open encoder" .-> X
    G -. "port in use" .-> X
```

A few details:

- **Colour space.** The camera is set to SMPTE 170M, the standard for standard-definition video. `rpicam-vid` uses it for sizes below 1280x720. The encoder is told the same, so colours are tagged correctly in the stream.
- **Stride.** The camera may pad each image row to a multiple of some size. The real row length (`cfg.stride`) is passed to the encoder so it reads the frames correctly.
- **The camera starts right away**, before any client connects. Frames encoded with no client connected are discarded.

## Who does what: two threads

`sender.cpp` has one thread of its own, the main loop. libcamera also runs an internal thread, which reports each finished frame.

```mermaid
flowchart LR
    subgraph LC["libcamera's thread"]
        CB["on_request_completed()"]
    end

    subgraph Shared["Shared between threads"]
        Q[("g_completed<br/>queue + mutex")]
        EV(["eventfd<br/>wake-up"])
    end

    subgraph Main["Main thread"]
        POLL["poll()"]
    end

    CB -- "push the finished frame" --> Q
    CB -- "signal" --> EV
    EV -- "wakes" --> POLL
    POLL -- "takes all finished frames" --> Q
```

The callback runs on libcamera's thread, so it does as little as possible: it puts the finished frame in a queue and wakes the main loop through an `eventfd`. All the work with the encoder and the network happens on the main thread, so the encoder and socket code needs no locking.

## The main loop

The main loop sleeps in `poll()` until something happens. It watches three things:

| Watched file descriptor | Wakes the loop when |
|---|---|
| The encoder (`/dev/video11`) | The encoder has finished reading a frame, or has an encoded packet ready |
| The `eventfd` | The camera has finished a frame |
| The listening socket | A client is connecting |

It also wakes once a second to check whether `Ctrl+C` was pressed. Each time it wakes, it runs four steps:

```mermaid
flowchart TD
    POLL["poll(): sleep until<br/>encoder, camera or network is ready"] --> S1

    S1["1 - Camera to encoder<br/>Give each finished camera frame<br/>to the encoder (by file descriptor)"]
    S1 -- "all encoder slots busy" --> DROP["Drop the frame:<br/>give it straight back to the camera"]
    S1 --> S2
    DROP --> S2

    S2["2 - Encoder back to camera<br/>Frames the encoder has finished<br/>reading go back to the camera<br/>to be filled again"] --> S3

    S3["3 - Encoder to network<br/>Send each H.264 packet to the client<br/>(or discard it if none is connected),<br/>then give the buffer back to the encoder"]
    S3 -- "send fails" --> DISC["Close the client,<br/>wait for a new one"]
    S3 --> S4
    DISC --> S4

    S4["4 - New client?<br/>Accept it if nobody is connected,<br/>and ask the encoder for a keyframe"] --> POLL
```

## The life of a camera buffer

The six camera buffers are allocated once at startup and reused for the whole run. Each one goes around this cycle about five times a second:

```mermaid
stateDiagram-v2
    [*] --> InCamera: queued at startup
    InCamera: In the camera<br/>(being filled with a frame)
    Completed: Finished<br/>(waiting in g_completed)
    InEncoder: In the encoder<br/>(being compressed)

    InCamera --> Completed: frame captured<br/>(libcamera thread)
    Completed --> InEncoder: step 1 - queue_input()
    Completed --> InCamera: step 1 - encoder busy,<br/>frame dropped
    InEncoder --> InCamera: step 2 - encoder done,<br/>request reused and requeued
```

The buffer is passed to the encoder by its **dmabuf file descriptor**, a Linux handle to a block of shared memory. The encoder reads the frame straight from the memory the camera wrote it into. The CPU never copies image data. This is what makes 30 fps comfortable on the Pi Zero 2 W's small CPU.

## The encoder

The Pi's H.264 encoder is a Linux V4L2 *memory-to-memory* device. Frames go in through one queue and compressed data comes out of another:

```mermaid
flowchart LR
    subgraph Encoder["/dev/video11 (bcm2835-codec)"]
        direction LR
        OUT["OUTPUT queue<br/>raw YUV 4:2:0 in<br/>6 slots, DMABUF"] --> HW(("H.264<br/>hardware")) --> CAP["CAPTURE queue<br/>H.264 out<br/>12 buffers x 512 KB, MMAP"]
    end

    CAMBUF["Camera buffers<br/>(dmabuf fds)"] -- "VIDIOC_QBUF" --> OUT
    OUT -- "VIDIOC_DQBUF:<br/>frame read, buffer free" --> CAMBUF
    CAP -- "VIDIOC_DQBUF:<br/>packet ready" --> SEND["send to client"]
    SEND -- "VIDIOC_QBUF:<br/>buffer free again" --> CAP
```

V4L2 names the queues from the application's point of view. The **OUTPUT** queue is where the program *outputs* raw frames to the device. The **CAPTURE** queue is where it *captures* encoded data back.

- **Input side (OUTPUT).** The program allocates no memory here. Each slot just points at a camera buffer through its dmabuf file descriptor. The `Encoder` class tracks which of the 6 slots are busy. The main loop remembers which camera request is in each slot, so it can give it back to the camera when the encoder is done.
- **Output side (CAPTURE).** The driver allocates 12 buffers of 512 KB, more than enough for a 640x480 frame. The program maps them into its memory with `mmap`, so it can send the H.264 data from them without a copy.
- **Settings.** The encoder is set up through V4L2 controls: keyframe period (`kIntraPeriod`), repeated headers (`--inline`), optionally the bitrate, and the frame rate.
- **Non-blocking.** The encoder is opened with `O_NONBLOCK`. Trying to take a buffer that isn't ready returns at once instead of waiting, so the main loop never gets stuck on the encoder.

## The network side

The sender is a TCP **server** with **one client at a time**, like `rpicam-vid --listen`.

```mermaid
sequenceDiagram
    participant P as Player
    participant S as sender.cpp
    participant E as Encoder

    Note over S: Camera and encoder running,<br/>packets discarded (no client)
    P->>S: TCP connect to port 5000
    S->>S: accept, set TCP_NODELAY and a 5 s send timeout
    S->>E: force keyframe
    E-->>S: keyframe (with SPS/PPS headers)
    S->>P: keyframe
    loop every frame (30 fps)
        E-->>S: H.264 packet
        S->>P: send immediately
    end
    P--xS: player closes / network lost
    S->>S: send fails, close client
    Note over S: Back to discarding packets,<br/>waiting for the next client
```

- **`TCP_NODELAY`.** This turns off Nagle's algorithm, which would otherwise hold back small packets to combine them. Each frame leaves the Pi immediately.
- **Keyframe on connect.** A new client cannot decode anything until it gets a keyframe. Forcing one right after `accept()` lets players such as VLC, or ffplay without `nobuffer`, start straight away. The player in `player/` discards the first packets while it works out the stream format, so it starts at the next regular keyframe, at most 1 second later.
- **A second client** that connects while one is already streaming is disconnected straight away.
- **A client that stops reading** is dropped. `send()` gives up after 5 seconds (`kSendTimeoutSeconds`). `MSG_NOSIGNAL` stops a closed connection from killing the program with SIGPIPE.
- **Unlike `rpicam-vid`**, the sender does not exit when the client disconnects. It waits for the next one.

## When the network is too slow

Wi-Fi on the Pi Zero 2 W can briefly slow down. The sender has no queue that can grow and add delay. Instead:

```mermaid
flowchart LR
    A["Wi-Fi slows down"] --> B["send() blocks<br/>until the data fits"]
    B --> C["Main loop is paused,<br/>so camera buffers<br/>are not returned"]
    C --> D["Camera runs out of<br/>empty buffers and<br/>skips frames"]
    D --> E["When the network recovers,<br/>the newest frames are sent"]
```

Frames are lost rather than delayed, which suits a live camera. If the encoder's input slots are all busy, a new camera frame is likewise dropped and returned to the camera at once.

## Shutting down

`Ctrl+C` (SIGINT) or SIGTERM sets the `g_quit` flag. The signal handler is installed without `SA_RESTART`, so a `poll()` in progress returns immediately and the loop ends. Cleanup then happens in a fixed order:

```mermaid
flowchart TD
    A["camera->stop()<br/>(pending requests are cancelled)"] --> B["Disconnect the completion callback"]
    B --> C["Close the client and listening sockets"]
    C --> D["Stop the encoder, unmap its buffers"]
    D --> E["Free the requests and camera buffers"]
    E --> F["Release the camera, stop the CameraManager"]
```

The encoder is stopped **before** the camera buffers are freed, because its input slots point at those buffers.

## Limitations

- **Settings are compiled in.** To change the size, frame rate, port or bitrate, edit the constants at the top of `sender.cpp` and rebuild.
- **One client at a time.**
- **Video only**, no audio, like the `rpicam-vid` command.
- **Uses the first camera** libcamera finds.
- **Raspberry Pi only.** It needs the Pi's hardware encoder at `/dev/video11`. That covers the Pi Zero 2 W and Pi 1–4. The Pi 5 has no hardware H.264 encoder, so it would not work there.
