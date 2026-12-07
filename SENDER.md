# How the sender works

The sender, [`sender/sender.cpp`](sender/sender.cpp), streams the Raspberry Pi camera over the network with very little delay. It does the same job as this command:

```
rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 --codec h264 --inline --flush -o udp://<receiver-ip>:5000
```

It is written for a **Raspberry Pi Zero 2 W** running Raspberry Pi OS Bookworm with a Pi camera such as the OV5647. On the other end, the [player](PLAYER.md) in `player/` shows the video.

It uses three pieces of the Pi's software and hardware:

| Part | Used for |
|---|---|
| **libcamera** | Controlling the camera and receiving its frames (the same library `rpicam-vid` uses) |
| **Hardware H.264 encoder** (`/dev/video11`) | Compressing frames to H.264 on the Pi's GPU instead of the CPU, through the Linux V4L2 API |
| **A UDP socket** | Sending the compressed video to the player |

It is a single source file. [`sender/Makefile`](sender/Makefile) builds it into the `sender` binary with `make`, on the Raspberry Pi. Build and run instructions are in the [README](README.md#raspberry-pi-camera-sender).

## The big picture

```mermaid
flowchart LR
    subgraph Pi["Raspberry Pi Zero 2 W: sender.cpp"]
        direction LR
        CAM["Camera<br/>(libcamera)"] -- "raw YUV frames<br/>(shared memory, no copy)" --> ENC["Hardware H.264<br/>encoder<br/>/dev/video11"]
        ENC -- "H.264 packets" --> NET["UDP socket:<br/>split into<br/>1400-byte datagrams"]
    end

    subgraph PC["Receiving computer"]
        PLAYER["player/ or ffplay<br/>listening on<br/>UDP port 5000"]
    end

    NET -- "raw H.264 over UDP<br/>to receiver-ip:5000" --> PLAYER
```

The sender is started with the receiving computer's address, for example `./sender 192.168.92.50`. UDP has no connection: the sender sends to that address from the start, whether or not a player is listening, and never waits for one.

The stream is a **raw H.264 byte stream**: just the encoded video, with no container format around it and no audio. `rpicam-vid` sends the same format, so anything that played the `rpicam-vid` stream plays this one too.

## How the command-line options map to the code

`rpicam-vid` takes its settings from the command line. `sender.cpp` takes the destination from its command line (`./sender <receiver-ip> [port]`) and has the other settings as constants at the top of the file:

| `rpicam-vid` option | In `sender.cpp` | What it does |
|---|---|---|
| `--width 640 --height 480` | `kWidth`, `kHeight` | Frame size requested from the camera |
| `--framerate 30` | `kFramerate` | Sets the camera's frame duration to 1/30 s, and tells the encoder the frame rate |
| `--codec h264` | The `Encoder` class | Uses the Pi's hardware H.264 encoder |
| `--inline` | `V4L2_CID_MPEG_VIDEO_REPEAT_SEQ_HEADER` | Repeats the stream headers (SPS/PPS) with every keyframe, so a player can start decoding from any keyframe |
| `--flush` | `send_datagrams()` right after each packet | Each encoded frame is sent as soon as it is ready, without collecting several first |
| `-o udp://<receiver-ip>:5000` | Command-line arguments, `resolve_receiver()`, `kDefaultPort` | Sends to the receiver's IP address (or host name) and port, 5000 by default |
| `-t 0` | The main loop runs until `Ctrl+C` | No time limit |
| `--nopreview` | (nothing) | No preview window is ever created |

Two settings have no matching option in the command:

| Setting | Value | Why |
|---|---|---|
| `kIntraPeriod` | 30 | A keyframe every 30 frames (1 second). The player can only start showing video at a keyframe, and a lost datagram damages the picture until the next one, so this keeps both waits short. |
| `kBitrate` | 0 | 0 leaves the encoder's default bitrate. Set it, for example to `2000000` for 2 Mbit/s, to limit bandwidth on a weak Wi-Fi link. Less data also means fewer datagrams to lose. |
| `kMaxDatagram` | 1400 | The largest datagram sent, in bytes ([below](#the-network-side)) |

## Startup

```mermaid
flowchart TD
    P["Read the receiver address and port,<br/>look up the address"] --> A
    A["Install Ctrl+C / SIGTERM handler,<br/>create the wake-up eventfd"] --> B["Start the libcamera CameraManager"]
    B --> C["Take the first camera<br/>and acquire it"]
    C --> D["Configure: 640x480, YUV 4:2:0,<br/>6 buffers, SMPTE 170M colours"]
    D --> E["Allocate 6 frame buffers,<br/>one capture request per buffer"]
    E --> F["Open and set up the encoder<br/>/dev/video11"]
    F --> G["Create the UDP socket"]
    G --> H["Start the camera at 30 fps,<br/>queue all 6 requests"]
    H --> I["Enter the main loop"]

    P -. "missing / bad address or port" .-> X[Print error and exit]
    B -. "fails" .-> X
    C -. "no camera / camera busy" .-> X
    D -. "format rejected" .-> X
    F -. "cannot open encoder" .-> X
    G -. "fails" .-> X
```

A few details:

- **Colour space.** The camera is set to SMPTE 170M, the standard for standard-definition video. `rpicam-vid` uses it for sizes below 1280x720. The encoder is told the same, so colours are tagged correctly in the stream.
- **Stride.** The camera may pad each image row to a multiple of some size. The real row length (`cfg.stride`) is passed to the encoder so it reads the frames correctly.
- **Streaming starts right away.** As soon as the camera runs, every encoded frame is sent to the receiver, whether or not a player is listening. If nothing is listening, the datagrams are simply dropped by the receiving computer.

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

The main loop sleeps in `poll()` until something happens. It watches two things:

| Watched file descriptor | Wakes the loop when |
|---|---|
| The encoder (`/dev/video11`) | The encoder has finished reading a frame, or has an encoded packet ready |
| The `eventfd` | The camera has finished a frame |

The UDP socket is not watched: the sender never receives anything. The loop also wakes once a second to check whether `Ctrl+C` was pressed. Each time it wakes, it runs three steps:

```mermaid
flowchart TD
    POLL["poll(): sleep until<br/>encoder, camera or network is ready"] --> S1

    S1["1 - Camera to encoder<br/>Give each finished camera frame<br/>to the encoder (by file descriptor)"]
    S1 -- "all encoder slots busy" --> DROP["Drop the frame:<br/>give it straight back to the camera"]
    S1 --> S2
    DROP --> S2

    S2["2 - Encoder back to camera<br/>Frames the encoder has finished<br/>reading go back to the camera<br/>to be filled again"] --> S3

    S3["3 - Encoder to network<br/>Send each H.264 packet to the receiver<br/>as 1400-byte datagrams,<br/>then give the buffer back to the encoder"]
    S3 -- "a datagram fails" --> COUNT["Count the error<br/>(the first one is printed)"]
    S3 --> POLL
    COUNT --> POLL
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
    CAP -- "VIDIOC_DQBUF:<br/>packet ready" --> SEND["send to receiver"]
    SEND -- "VIDIOC_QBUF:<br/>buffer free again" --> CAP
```

V4L2 names the queues from the application's point of view. The **OUTPUT** queue is where the program *outputs* raw frames to the device. The **CAPTURE** queue is where it *captures* encoded data back.

- **Input side (OUTPUT).** The program allocates no memory here. Each slot just points at a camera buffer through its dmabuf file descriptor. The `Encoder` class tracks which of the 6 slots are busy. The main loop remembers which camera request is in each slot, so it can give it back to the camera when the encoder is done.
- **Output side (CAPTURE).** The driver allocates 12 buffers of 512 KB, more than enough for a 640x480 frame. The program maps them into its memory with `mmap`, so it can send the H.264 data from them without a copy.
- **Settings.** The encoder is set up through V4L2 controls: keyframe period (`kIntraPeriod`), repeated headers (`--inline`), optionally the bitrate, and the frame rate.
- **Non-blocking.** The encoder is opened with `O_NONBLOCK`. Trying to take a buffer that isn't ready returns at once instead of waiting, so the main loop never gets stuck on the encoder.

## The network side

The sender sends **UDP datagrams** to one address: the receiver given on the command line.

```mermaid
sequenceDiagram
    participant E as Encoder
    participant S as sender.cpp
    participant N as Network (Wi-Fi)
    participant P as Player (receiver:5000)

    Note over S,P: No connection: sending starts at once,<br/>even if no player is listening yet
    loop every frame (30 fps)
        E-->>S: H.264 packet (e.g. 6 KB)
        S->>N: datagram 1 (1400 bytes)
        S->>N: datagram 2 (1400 bytes)
        S->>N: ... last datagram (the rest)
        N->>P: datagrams (some may be lost)
    end
    Note over P: Player starts later: it begins<br/>decoding at the next keyframe
```

- **Datagrams of at most 1400 bytes.** One encoded frame can be from a few hundred bytes to tens of kilobytes, so `send_datagrams()` cuts it into pieces of at most `kMaxDatagram` (1400) bytes. A 1400-byte datagram plus its headers fits in one Ethernet or Wi-Fi packet (MTU 1500), so the network never has to split it. If it did, losing any one piece would lose the whole datagram.
- **The pieces are not labelled.** The datagrams are just consecutive slices of the raw H.264 byte stream. The player joins them back into one stream and finds the frame boundaries from the start codes in the H.264 data. This is the same format `rpicam-vid -o udp://` sends.
- **Lost datagrams are not resent.** A lost datagram leaves a hole in a frame. The decoder skips what it cannot decode, and the picture is damaged until the next keyframe, at most 1 second later (`kIntraPeriod`). Unlike TCP, a loss never holds back the frames after it, so the delay stays low.
- **`--inline` matters even more with UDP.** The player usually starts in the middle of the stream. Because the stream headers (SPS/PPS) are repeated with every keyframe, it can start at any keyframe.
- **Send errors don't stop the sender.** If a datagram cannot be sent, for example while Wi-Fi is down, the error is counted, and only the first one is printed. The total is printed at exit. Sending continues with the next frame.
- **`sendto()` without `connect()`.** On a "connected" UDP socket, Linux reports an error on the next send when the receiver's port is closed (no player running). The sender doesn't connect the socket, so a missing player never causes errors.
- **Receiver address.** `resolve_receiver()` uses `getaddrinfo()`, so the receiver can be an IPv4 address or a host name (for example `mypc.local`).

The sender can be started before or after the player, and either can be restarted while the other keeps running. The player picks the stream up at the next keyframe.

## When the network is too slow

Wi-Fi on the Pi Zero 2 W can briefly slow down. The sender keeps no queue of its own that could grow and add delay:

```mermaid
flowchart LR
    A["Wi-Fi slows down"] --> B["The kernel's socket<br/>send buffer fills up"]
    B --> C["sendto() waits for space:<br/>the main loop pauses,<br/>camera buffers are not returned"]
    C --> D["Camera runs out of<br/>empty buffers and<br/>skips frames"]
    D --> E["When the network recovers,<br/>the newest frames are sent"]
    A --> F["Datagrams lost on the air<br/>are gone: the picture is damaged<br/>until the next keyframe"]
```

Frames are lost rather than delayed, which suits a live camera. If the encoder's input slots are all busy, a new camera frame is likewise dropped and returned to the camera at once.

## Shutting down

`Ctrl+C` (SIGINT) or SIGTERM sets the `g_quit` flag. The signal handler is installed without `SA_RESTART`, so a `poll()` in progress returns immediately and the loop ends. Cleanup then happens in a fixed order:

```mermaid
flowchart TD
    A["camera->stop()<br/>(pending requests are cancelled)"] --> B["Disconnect the completion callback"]
    B --> C["Print the send error count,<br/>close the UDP socket"]
    C --> D["Stop the encoder, unmap its buffers"]
    D --> E["Free the requests and camera buffers"]
    E --> F["Release the camera, stop the CameraManager"]
```

The encoder is stopped **before** the camera buffers are freed, because its input slots point at those buffers.

## Limitations

- **Settings are compiled in.** To change the size, frame rate or bitrate, edit the constants at the top of `sender.cpp` and rebuild. The receiver and port are given on the command line.
- **One receiver.** The stream goes to one address. To show it on several computers, run one sender per receiver, or send to a broadcast or multicast address (not tried).
- **Always sending.** The stream uses network bandwidth even when no player is listening.
- **Video only**, no audio, like the `rpicam-vid` command.
- **Uses the first camera** libcamera finds.
- **Raspberry Pi only.** It needs the Pi's hardware encoder at `/dev/video11`. That covers the Pi Zero 2 W and Pi 1–4. The Pi 5 has no hardware H.264 encoder, so it would not work there.
