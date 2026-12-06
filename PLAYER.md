# How `player.cpp` works

`player.cpp` is a small, low-latency video player for the webcam stream. It does the same job as this command:

```
ffplay -fflags nobuffer -flags low_delay -framedrop -probesize 32 -analyzeduration 0 tcp://192.168.92.110:5000
```

It is built on the same libraries as ffplay:

| Library | Used for |
|---|---|
| **libavformat** (FFmpeg) | Opening the TCP connection and splitting the incoming bytes into video packets |
| **libavcodec** (FFmpeg) | Decoding H.264 packets into images (frames) |
| **libswscale** (FFmpeg) | Converting frames to the pixel format SDL displays, when needed |
| **SDL2** | The window, keyboard input and drawing the frames on screen |

Build and run instructions are in the [README](README.md#low-latency-tcp-player).

## The big picture

The camera side listens on a TCP port. That is usually [`sender.cpp`](SENDER.md) on a Raspberry Pi, but `rpicam-vid` or the `ffmpeg` sender from the README work too. The player connects to it, decodes the video and shows each new frame as soon as it is ready.

```mermaid
flowchart LR
    subgraph Sender["sender.cpp (Raspberry Pi)"]
        CAM[Camera] --> ENC[H.264 encoder]
        ENC --> LISTEN["TCP server<br/>listening on :5000"]
    end

    subgraph Player["player.cpp"]
        direction LR
        DEMUX["libavformat<br/>read packets"] --> DEC["libavcodec<br/>decode"]
        DEC --> MAILBOX[("Latest-frame<br/>mailbox")]
        MAILBOX --> CONV["libswscale<br/>convert if needed"]
        CONV --> SDL["SDL2<br/>draw in window"]
    end

    LISTEN -- "H.264 over TCP" --> DEMUX
```

The program works in three stages:

1. **Startup** (main thread): connect, detect the stream, open the decoder, create the window.
2. **Decoding** (decoder thread): read and decode packets as fast as they arrive.
3. **Display** (main thread): show the newest decoded frame and handle window and keyboard events.

## Stage 1: Startup

```mermaid
flowchart TD
    A["Parse URL<br/>(argv[1] or tcp://192.168.92.110:5000)"] --> B["avformat_open_input<br/>fflags=nobuffer, probesize=32, analyzeduration=0"]
    B --> C["avformat_find_stream_info<br/>detect codec and stream layout"]
    C --> D["av_find_best_stream<br/>pick the video stream"]
    D --> E["avcodec_open2<br/>flags=low_delay, threads=auto"]
    E --> F["Create hidden SDL window"]
    F --> G["Start decoder thread"]
    G --> H["Enter display loop"]

    B -. "connection refused" .-> X[Print error and exit]
    C -. "no stream info" .-> X
    D -. "no video stream" .-> X
    E -. "no decoder" .-> X
```

### How the ffplay options map to the code

Each ffplay command-line option becomes an FFmpeg option set in the code:

| ffplay option | Where it goes in `player.cpp` | What it does |
|---|---|---|
| `-fflags nobuffer` | `avformat_open_input` options | Does not keep the packets read while detecting the stream. Starts playback sooner. |
| `-probesize 32` | `avformat_open_input` options | Reads only 32 bytes to work out the stream format, instead of the default 5 MB |
| `-analyzeduration 0` | `avformat_open_input` options | Does not spend time analysing the stream before playing it |
| `-flags low_delay` | `avcodec_open2` options | Tells the decoder to output each frame as soon as possible instead of holding frames back |
| `-framedrop` | The latest-frame mailbox ([below](#the-latest-frame-mailbox-framedrop)) | Skips frames that the screen cannot keep up with, so delay never builds up |
| `tcp://…:5000` | The first command-line argument | The player connects to this address as a TCP client |

The decoder also gets `threads=auto`, which is what ffplay uses. Decoders can split work across threads in two ways:

- **Frame threading** decodes several frames in parallel. Each extra thread adds one frame of delay.
- **Slice threading** splits one frame across threads and adds no delay.

With `low_delay` set, libavcodec turns frame threading off and uses slice threading only. The decoder still uses several CPU cores without adding delay.

### The window appears with the first frame

With such a small probe, FFmpeg may not know the video size at startup. So the window is created **hidden**. It is resized to the video size and shown only when the first frame arrives.

## Stage 2: The decoder thread

`decode_thread()` runs a simple loop. It reads a packet, sends it to the decoder, and collects any finished frames:

```mermaid
flowchart TD
    START([Thread starts]) --> READ["av_read_frame<br/>(blocks until data arrives)"]
    READ -- "error or end of stream" --> FLUSH["Send NULL to the decoder<br/>to flush the remaining frames"]
    FLUSH --> RECV
    READ -- "packet from another stream" --> READ
    READ -- "video packet" --> SEND["avcodec_send_packet"]
    SEND -- "corrupt packet" --> LOG["Print warning,<br/>keep going"] --> READ
    SEND -- ok --> RECV{"avcodec_receive_frame<br/>frame ready?"}
    RECV -- yes --> PUT["Put the frame in the mailbox<br/>(replacing any unshown frame)"]
    PUT --> WAKE{"Was the mailbox<br/>empty before?"}
    WAKE -- yes --> PUSH["Push a wake-up event<br/>to the main thread"] --> RECV
    WAKE -- no --> RECV
    RECV -- "no, needs more data" --> QUIT{"Quit requested<br/>or stream ended?"}
    QUIT -- no --> READ
    QUIT -- yes --> END([Thread exits])
```

A corrupt packet does not stop the player. This happens, for example, when you connect partway through the stream. The player prints a warning and keeps going, and the picture appears at the next keyframe.

## The latest-frame mailbox (`-framedrop`)

The decoder thread and the display share **one slot**: the `LatestFrame` struct, protected by a mutex. There is no queue.

- The decoder always **overwrites** the slot with its newest frame.
- The display always **takes** whatever is in the slot.

If the display falls behind (for example, the window is being dragged or the GPU is busy), the frames it missed are simply replaced. They are counted as "dropped" and never shown. So the image on screen is never more than one frame behind the decoder.

```mermaid
sequenceDiagram
    participant D as Decoder thread
    participant M as Mailbox (1 slot)
    participant W as Main thread (display)

    D->>M: frame 1 (slot was empty)
    D-->>W: wake-up event
    D->>M: frame 2 replaces frame 1 (frame 1 dropped)
    Note over D,M: No second wake-up: one is already pending
    W->>M: take the frame
    M-->>W: frame 2
    W->>W: convert and draw frame 2
    D->>M: frame 3 (slot was empty)
    D-->>W: wake-up event
    W->>M: take the frame
    M-->>W: frame 3
```

A wake-up event is sent only when the slot goes from empty to full. This stops events from piling up in SDL's queue when the decoder runs faster than the display.

A normal player would instead queue frames and show each one at its timestamp. That gives smooth playback but adds delay. This player shows frames as soon as they arrive, which suits a live camera.

## Stage 3: The display loop (main thread)

The main thread sleeps in `SDL_WaitEvent`, so it uses no CPU when nothing is happening. It reacts to four kinds of event:

```mermaid
flowchart TD
    WAIT["SDL_WaitEvent<br/>(sleeps until something happens)"] --> TYPE{Event type}
    TYPE -- "window closed,<br/>q or Esc" --> QUIT["Set quit flag"]
    TYPE -- "window resized<br/>or exposed" --> REDRAW["Redraw the current texture"] --> WAIT
    TYPE -- "wake-up from decoder" --> TAKE["Take the frame from the mailbox"]
    TYPE -- other --> WAIT

    TAKE --> SIZE{"First frame or<br/>size changed?"}
    SIZE -- yes --> TEX["Create texture of that size,<br/>size and show the window<br/>(first frame only)"] --> FMT
    SIZE -- no --> FMT{"Pixel format<br/>YUV 4:2:0?"}
    FMT -- yes --> UPLOAD["Upload the planes straight<br/>to the SDL texture"]
    FMT -- no --> SWS["libswscale converts<br/>to YUV 4:2:0"] --> UPLOAD
    UPLOAD --> DRAW["Clear, copy texture, present"] --> WAIT
```

A few details:

- **Pixel format.** SDL displays YUV 4:2:0 images (`SDL_PIXELFORMAT_IYUV`). Most H.264 camera streams, including those from `sender.cpp` and `rpicam-vid`, already decode to that format, so frames are uploaded without conversion. Anything else, such as YUV 4:4:4, goes through libswscale first.
- **Aspect ratio.** `SDL_RenderSetLogicalSize` keeps the video's aspect ratio when the window is resized. It adds black bars where needed.
- **Renderer.** The player asks SDL for a GPU-accelerated renderer. If there isn't one, it falls back to a software renderer.

## Shutting down

The tricky part of shutting down is that the decoder thread may be stuck inside `av_read_frame`, waiting for network data that may never come. A shared `g_quit` flag solves this:

```mermaid
sequenceDiagram
    participant U as User
    participant W as Main thread
    participant D as Decoder thread
    participant F as libavformat

    U->>W: close window / q / Esc / Ctrl+C
    W->>W: g_quit = true
    Note over D,F: Decoder is blocked waiting for data
    F->>F: calls interrupt_cb() periodically
    F-->>D: interrupt_cb returns 1, so the read is aborted
    D->>D: loop sees g_quit, thread exits
    W->>D: join()
    W->>W: print frame stats, free FFmpeg and SDL resources
```

`interrupt_cb` is registered on the format context. libavformat calls it regularly while it waits on the socket, and the wait is aborted as soon as it returns 1.

SDL turns `Ctrl+C` (SIGINT) and SIGTERM into a quit event, so these also shut the player down cleanly.

When the stream ends (for example, the sender stops), the decoder thread exits and the last frame stays on screen until you close the window. ffplay does the same by default.

On exit the player prints a line like this:

```
Frames shown: 118, dropped to keep latency low: 0
```

A steadily growing "dropped" count means the display cannot keep up with the stream's frame rate.

## What the sender needs to do

1. **Listen for the connection.** The player is a TCP *client*. The sender must be the server. `sender.cpp` always is. With other senders, use `--listen` in `rpicam-vid` or `?listen=1` in `ffmpeg`.
2. **Send keyframes regularly.** This is the main trade-off of the low-latency flags. With `nobuffer`, the packets read during stream detection are thrown away, and the first keyframe usually goes with them. The decoder cannot show anything until the *next* keyframe:

```mermaid
gantt
    title What happens after connecting
    dateFormat X
    axisFormat %s
    section Stream
    Keyframe (thrown away during detection) :crit, 0, 1
    Frames that need the lost keyframe (cannot be decoded) :active, 1, 30
    Next keyframe :milestone, 30, 30
    Frames decode and display :done, 30, 60
```

The time until the picture appears equals the keyframe interval. `sender.cpp` sends a keyframe every 30 frames (1 second) and repeats the stream headers with each one, so it needs no extra setup. The `ffmpeg` sender in the README uses `-g 30`, a keyframe every second at 30 fps. Without it, libx264 sends one only every 250 frames, which means about 8 seconds of black window. With `rpicam-vid`, the `--intra` option sets the keyframe interval. `--inline` makes it send the stream headers (SPS/PPS) with every keyframe, which the decoder needs when it joins mid-stream.

## Limitations

- **Video only.** Audio streams are ignored.
- **No timing.** Frames are shown when they arrive, not at their timestamps. If the network delivers frames in bursts, playback will be uneven rather than delayed. This is deliberate for a live camera.
- **No automatic reconnect.** If the connection drops, restart the player.
