# How the player works

The player in the [`player/`](player/) folder is a small, low-latency video player for the webcam stream. It does the same job as this command:

```
ffplay -fflags nobuffer -flags low_delay -framedrop -probesize 32 -analyzeduration 0 -f h264 udp://0.0.0.0:5000
```

It is built on the same libraries as ffplay:

| Library | Used for |
|---|---|
| **libavformat** (FFmpeg) | Receiving the stream from the network (UDP) and splitting the incoming bytes into video packets |
| **libavcodec** (FFmpeg) | Decoding H.264 packets into images (frames) |
| **libswscale** (FFmpeg) | Converting frames to the pixel format SDL displays, when needed |
| **SDL2** | The window, keyboard input and drawing the frames on screen |

Build and run instructions are in the [README](README.md#low-latency-player).

## The big picture

The camera side sends the video as UDP datagrams to the receiving computer's IP address. That is usually [`sender.cpp`](SENDER.md) on a Raspberry Pi, but `rpicam-vid` or the `ffmpeg` sender from the README work too. The player listens on UDP port 5000, decodes the video and shows each new frame as soon as it is ready.

```mermaid
flowchart LR
    subgraph Sender["sender.cpp (Raspberry Pi)"]
        CAM[Camera] --> ENC[H.264 encoder]
        ENC --> SEND["UDP datagrams<br/>to receiver:5000"]
    end

    subgraph Player["player/"]
        direction LR
        DEMUX["libavformat<br/>read packets"] --> DEC["libavcodec<br/>decode"]
        DEC --> MAILBOX[("Latest-frame<br/>mailbox")]
        MAILBOX --> CONV["libswscale<br/>convert if needed"]
        CONV --> SDL["SDL2<br/>draw in window"]
    end

    SEND -- "raw H.264 over UDP" --> DEMUX
```

The program works in three stages:

1. **Startup** (main thread): listen on the UDP port, wait for the stream, open the decoder, create the window.
2. **Decoding** (decoder thread): read and decode packets as fast as they arrive.
3. **Display** (main thread): show the newest decoded frame and handle window and keyboard events.

## Code layout

| File | What it contains |
|---|---|
| [`player/main.cpp`](player/main.cpp) | The display side: command-line argument, SDL window, display loop, pixel-format conversion, shutdown |
| [`player/decoder.hpp`](player/decoder.hpp), [`player/decoder.cpp`](player/decoder.cpp) | The `StreamDecoder` class: network input, stream detection, the decoder thread and the latest-frame mailbox |
| [`player/overlay.hpp`](player/overlay.hpp), [`player/overlay.cpp`](player/overlay.cpp) | The `Overlay` class: graphics drawn on top of the video ([below](#effects-overlay-and-noise)) |
| [`player/noise.hpp`](player/noise.hpp), [`player/noise.cpp`](player/noise.cpp) | The `NoiseFilter` class: random noise added to the video frames, off by default ([below](#effects-overlay-and-noise)) |
| [`player/test/overlay_test.cpp`](player/test/overlay_test.cpp), [`player/test/noise_test.cpp`](player/test/noise_test.cpp) | Programs that show each effect on its own, without a stream ([below](#trying-the-effects-without-a-stream)) |
| [`player/Makefile`](player/Makefile) | Builds the `player` binary (`make`) and the test programs (`make tests`) |

`main.cpp` uses SDL and libswscale but not the network or decoder APIs. `decoder.cpp` uses libavformat and libavcodec and knows nothing about SDL. They meet through five `StreamDecoder` methods:

```mermaid
classDiagram
    class StreamDecoder {
        +open(url) bool
        +start(on_new_frame)
        +stop()
        +take_latest_frame(dst) bool
        +dropped_frames() uint64_t
        -run()
        -interrupt_cb(opaque)$ int
    }
    class main_cpp["main.cpp"] {
        SDL window and display loop
    }
    main_cpp --> StreamDecoder : uses
    main_cpp --> Overlay : draws
    main_cpp --> NoiseFilter : applies
    class Overlay {
        +set_enabled(enabled)
        +add(kind)
        +add_dot(x, y, radius, color)
        +add_datetime(corner, scale, color)
        +clear()
        +draw(renderer, video_w, video_h)
    }
    class NoiseFilter {
        +set_enabled(enabled)
        +set_strength(strength)
        +apply(frame) bool
    }
```

| Method | Called from | What it does |
|---|---|---|
| `open(url, format)` | main thread, at startup | Opens the URL and the decoder (stage 1). `format` forces the input format, like ffplay's `-f`. Returns `false`, after printing why, if it fails. |
| `start(on_new_frame)` | main thread | Starts the decoder thread (stage 2). `on_new_frame` is called *on the decoder thread* when a new frame is ready. `main.cpp` passes a function that pushes an SDL wake-up event. |
| `take_latest_frame(dst)` | main thread, in the display loop | Moves the newest frame into `dst`, or returns `false` if nothing new has arrived |
| `stop()` | main thread, at shutdown | Stops the decoder thread, even if it is waiting for network data |
| `dropped_frames()` | main thread, at exit | How many frames were replaced before the display took them |

The `StreamDecoder` destructor calls `stop()` and frees the FFmpeg resources, so returning early from `main()` cleans up correctly.

## Stage 1: Startup

`main()` reads the URL, then `StreamDecoder::open()` does the FFmpeg setup. Back in `main()`, the window is created and the decoder thread started:

```mermaid
flowchart TD
    A["main.cpp: parse URL<br/>(default udp://0.0.0.0:5000)"] --> B
    subgraph OPEN["StreamDecoder::open() in decoder.cpp"]
        B["avformat_open_input<br/>fflags=nobuffer, probesize=32, analyzeduration=0<br/>format h264 for udp://"]
        B --> C["avformat_find_stream_info<br/>detect codec and stream layout"]
        C --> D["av_find_best_stream<br/>pick the video stream"]
        D --> E["avcodec_open2<br/>flags=low_delay, threads=auto"]
    end
    E --> F["main.cpp: create hidden SDL window"]
    F --> G["decoder.start(): start decoder thread"]
    G --> H["main.cpp: enter display loop"]

    B -. "port in use / connection refused" .-> X[Print error and exit]
    C -. "no stream info" .-> X
    D -. "no video stream" .-> X
    E -. "no decoder" .-> X
```

### How the ffplay options map to the code

Each ffplay command-line option becomes an FFmpeg option set in the code:

| ffplay option | Where it goes in the code | What it does |
|---|---|---|
| `-fflags nobuffer` | `avformat_open_input` options in `StreamDecoder::open()` | Does not keep the packets read while detecting the stream. Starts playback sooner. |
| `-probesize 32` | `avformat_open_input` options in `StreamDecoder::open()` | Reads only 32 bytes to work out the stream format, instead of the default 5 MB |
| `-analyzeduration 0` | `avformat_open_input` options in `StreamDecoder::open()` | Does not spend time analysing the stream before playing it |
| `-flags low_delay` | `avcodec_open2` options in `StreamDecoder::open()` | Tells the decoder to output each frame as soon as possible instead of holding frames back |
| `-framedrop` | The latest-frame mailbox ([below](#the-latest-frame-mailbox-framedrop)) | Skips frames that the screen cannot keep up with, so delay never builds up |
| `-f h264` | `open()`'s `format` argument, passed by `main()` for `udp://` URLs | Skips format detection: the stream is known to be raw H.264. A UDP receiver usually joins in the middle of the stream, where 32 bytes of arbitrary data cannot be relied on to detect the format. |
| `udp://0.0.0.0:5000` | The URL: the default, or the first command-line argument, read in `main()` | Listens on UDP port 5000 on every network interface. Other FFmpeg URLs work too, e.g. `tcp://HOST:PORT` connects to a TCP sender. |

For `udp://` URLs, `open()` also sets FFmpeg's `overrun_nonfatal` option. libavformat collects incoming datagrams in a buffer on its own thread. If that buffer ever overflows, the oldest data is lost, like any lost UDP data, instead of the stream stopping with an error.

The decoder also gets `threads=auto`, which is what ffplay uses. Decoders can split work across threads in two ways:

- **Frame threading** decodes several frames in parallel. Each extra thread adds one frame of delay.
- **Slice threading** splits one frame across threads and adds no delay.

With `low_delay` set, libavcodec turns frame threading off and uses slice threading only. The decoder still uses several CPU cores without adding delay.

### The window appears with the first frame

With such a small probe, FFmpeg may not know the video size at startup. So the window is created **hidden**. It is resized to the video size and shown only when the first frame arrives.

## Stage 2: The decoder thread

`StreamDecoder::run()` in `decoder.cpp` runs on the decoder thread. It is a simple loop: it reads a packet, sends it to the decoder, and collects any finished frames.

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
    WAKE -- yes --> PUSH["Call on_new_frame():<br/>main.cpp pushes an SDL<br/>wake-up event"] --> RECV
    WAKE -- no --> RECV
    RECV -- "no, needs more data" --> QUIT{"Quit requested<br/>or stream ended?"}
    QUIT -- no --> READ
    QUIT -- yes --> END([Thread exits])
```

A corrupt packet does not stop the player. This happens when the player joins partway through the stream, and whenever datagrams are lost on the network. The player prints a warning and keeps going, and the picture appears at the next keyframe.

## The latest-frame mailbox (`-framedrop`)

The decoder thread and the display share **one slot**: the `latest_` frame inside `StreamDecoder`, protected by a mutex. There is no queue.

- The decoder thread always **overwrites** the slot with its newest frame.
- The display always **takes** whatever is in the slot, with `take_latest_frame()`.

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

## Stage 3: The display loop (main thread, `main.cpp`)

The main thread sleeps in `SDL_WaitEvent`, so it uses no CPU when nothing is happening. It reacts to five kinds of event:

```mermaid
flowchart TD
    WAIT["SDL_WaitEvent<br/>(sleeps until something happens)"] --> TYPE{Event type}
    TYPE -- "window closed,<br/>q or Esc" --> QUIT["Set quit flag"]
    TYPE -- "Up / Down key" --> STRENGTH["Change the noise strength,<br/>update the window title"] --> WAIT
    TYPE -- "window resized<br/>or exposed" --> REDRAW["Redraw the current texture<br/>and the overlay"] --> WAIT
    TYPE -- "wake-up from decoder" --> TAKE["decoder.take_latest_frame()"]
    TYPE -- other --> WAIT

    TAKE --> SIZE{"First frame or<br/>size changed?"}
    SIZE -- yes --> TEX["Create texture of that size,<br/>size and show the window<br/>(first frame only)"] --> FMT
    SIZE -- no --> FMT{"Pixel format<br/>YUV 4:2:0?"}
    FMT -- yes --> NOISE["noise.apply()<br/>(does nothing while disabled)"]
    FMT -- no --> SWS["libswscale converts<br/>to YUV 4:2:0"] --> NOISE
    NOISE --> UPLOAD["Upload the planes<br/>to the SDL texture"]
    UPLOAD --> DRAW["Clear, copy texture,<br/>overlay.draw(), present"] --> WAIT
```

A few details:

- **Pixel format.** SDL displays YUV 4:2:0 images (`SDL_PIXELFORMAT_IYUV`). Most H.264 camera streams, including those from `sender.cpp` and `rpicam-vid`, already decode to that format, so frames are uploaded without conversion. Anything else, such as YUV 4:4:4, goes through libswscale first.
- **Aspect ratio.** `SDL_RenderSetLogicalSize` keeps the video's aspect ratio when the window is resized. It adds black bars where needed.
- **Renderer.** The player asks SDL for a GPU-accelerated renderer. If there isn't one, it falls back to a software renderer.

## Effects: overlay and noise

Two effects can change what you see. They work at different points, so they behave differently:

```mermaid
flowchart LR
    FRAME["Decoded frame<br/>(YUV 4:2:0)"] --> NOISE["NoiseFilter<br/>changes the frame's pixels"]
    NOISE --> TEX["SDL texture"]
    TEX --> RENDER["Renderer"]
    OVERLAY["Overlay<br/>drawn on top"] --> RENDER
    RENDER --> WINDOW["Window"]
```

| | Overlay (`overlay.cpp`) | Noise (`noise.cpp`) |
|---|---|---|
| **What it does** | Draws graphics on top of the video: a red dot in the middle and/or the date and time in the corner | Shifts each pixel's brightness by a random amount, like camera grain |
| **Where it works** | On the SDL renderer, after the video texture is drawn | On the frame's pixel data, before it is uploaded to the texture |
| **Changes the video pixels?** | No. It is drawn over them. | Yes |
| **Default** | Off. Turn it on with `--overlay[=LIST]` | Off. Turn it on with `--noise` |
| **Set up in** | Command line (`--overlay[=LIST]` / `--no-overlay`), which `main.cpp` passes to `Overlay::add()` | Command line (`--noise[=STRENGTH]`), and the Up / Down keys while playing |

### Overlay

The overlay is made of **elements**, chosen by name:

| Name | Element |
|---|---|
| `dot` | A red dot in the middle of the video |
| `datetime` | The current date and time in the top-left corner, white on a see-through dark box, like a security camera: `2026-12-07 15:44:47` |

The overlay is **off** by default. Choose elements with `--overlay`:

```
./player                            # no overlay (default)
./player --overlay                  # dot only
./player --overlay=datetime         # date and time only
./player --overlay=dot,datetime     # both
./player --no-overlay               # no overlay, stated explicitly
```

`--overlay` without a list means `dot`. If several overlay options are given, the last one wins. An unknown name is rejected with the list of valid names.

The names are handled in `overlay.hpp` / `overlay.cpp`, so the player and `overlay_test` accept exactly the same lists:

- `OverlayKind` lists the ready-made elements, and `parse_overlay_list()` turns `"dot,datetime"` into them. `kOverlayKindNames` holds the names for help messages.
- `Overlay::add(kind)` adds an element with its standard look and position. It calls the general methods: `add_dot(x, y, radius, color)` and `add_datetime(corner, scale, color)`.

`main.cpp` sets up the overlay before the display loop:

```cpp
Overlay overlay;
for (OverlayKind kind : opts.overlays)
    overlay.add(kind);
overlay.set_enabled(!opts.overlays.empty());
```

`set_enabled(false)` makes `draw()` return without drawing anything. The elements are kept, so the overlay could be switched back on while playing, for example from a key, without setting it up again.

Common to all elements:

- **Sizes** are in video pixels. The renderer's logical size is the video size, so the overlay grows and shrinks with the window, like the video does.
- **Colour** includes alpha. Elements are drawn with alpha blending, so `a` below 255 makes them see-through.
- The overlay is redrawn every time the window is redrawn: on every new frame, and when the window is resized or uncovered.
- `draw()` saves and restores the renderer's draw colour, because `SDL_RenderClear()` uses it to paint the black bars.

#### The dot

- **Position** is a fraction of the video size: `(0.5, 0.5)` is the middle, `(0, 0)` the top-left corner. The dot stays in the same place in the picture whatever the video size.
- SDL2 has no circle primitive, so `fill_circle()` draws a filled circle as one horizontal line per row.

#### The date and time

```mermaid
flowchart LR
    A["std::time + localtime_r<br/>(this computer's clock)"] --> B["strftime<br/>'%Y-%m-%d %H:%M:%S'"]
    B --> C["Dark box,<br/>alpha 128"]
    C --> D["Each character:<br/>5x7 font pixels drawn<br/>as filled squares"]
```

- **The time is the receiving computer's**, read each time the overlay is drawn. It is not when the Pi captured the frame: the raw H.264 stream carries no wall-clock time. Both computers' clocks should be set correctly (for example with NTP) if the timestamp matters.
- **It updates with the video.** The player redraws on every new frame, so the clock ticks while the stream plays. If the stream stops, the picture and the clock stop together, which shows the video is frozen.
- **Built-in font.** SDL2 cannot draw text by itself. Instead of adding a font library and a font file, `overlay.cpp` contains a tiny 5x7 pixel font with only the characters a date and time need: digits, `-`, `:`, `/` and space. Each font pixel is drawn as a filled square, all in one `SDL_RenderFillRects()` call.
- **Size.** The `scale` argument of `add_datetime()` is the size of one font pixel in video pixels. `add(OverlayKind::DateTime)` passes 0, which picks it from the video height: 2 at 480 lines, so the text is 14 video pixels tall. The box sits `4 x scale` pixels from the corner.
- **Corner.** `add_datetime()` can place the box in any corner (`Overlay::Corner`). The ready-made element uses the top-left one.

New kinds of graphics (lines, rectangles, other text) can be added the same way: an `add_...()` method that stores the element and code in `draw()` that draws it. To make one selectable by name, add it to `OverlayKind`, `kind_from_name()`, `kOverlayKindNames` and `Overlay::add()`.

### Noise

The noise is **off** unless the player is started with `--noise`:

```
./player --noise       # strength 20 (the default)
./player --noise=40    # strength 40
```

The strength is the largest brightness change: each pixel's brightness moves by a random amount from -strength to +strength (on a 0–255 scale). It must be from 0 to 255. Colour (the U and V planes) is not changed.

While the player runs with `--noise`, the user controls the strength:

| Key | Effect |
|---|---|
| **Up** | Strength + 5 (up to 255) |
| **Down** | Strength - 5 (down to 0, which shows the video without noise) |

The new strength is used from the next frame. It is shown in the window title, for example `udp://0.0.0.0:5000  |  noise 25 (Up/Down to change)`, and printed in the terminal. Without `--noise`, Up and Down only print a reminder to start the player with `--noise`.

In `main.cpp`, `parse_args()` reads the options into an `Options` struct. The "Effects" section then sets up the filter from it:

```cpp
NoiseFilter noise(opts.noise_strength);
noise.set_enabled(opts.noise);
```

A few details:

- **The decoder's frames are never changed.** The H.264 decoder may still use a frame's memory to decode the next frames. If noise were written into that memory, it would spread into later frames. `apply()` calls `av_frame_make_writable()`, which copies the frame first if the decoder still holds it. Frames that went through libswscale are already a private copy, so nothing extra is copied.
- **Fast random numbers.** At 640x480 and 30 fps, the filter needs about 9 million random numbers per second. It uses xorshift32, a very simple generator that is fast and random enough for visual noise. It is seeded from `std::random_device`, so the pattern differs on every run.
- **Disabled costs nothing.** While disabled, `apply()` returns at once without touching or copying the frame.

### Trying the effects without a stream

The `test/` folder has one small program per effect. They need no sender, and show the effect at 640x480, the size `sender.cpp` transmits. Build and run them from the `player/` folder:

```
make tests
./test/overlay_test                 # all elements: dot and datetime
./test/overlay_test datetime        # only the chosen elements, same names as --overlay=LIST
./test/noise_test
```

| Program | What it shows |
|---|---|
| `test/overlay_test [LIST]` | The overlay elements in `LIST` (default: all of them), drawn over a grey checkerboard that stands in for the video. `LIST` uses the same names as the player's `--overlay=LIST`. There is no video to trigger redraws, so it redraws 4 times a second to keep the clock running. Resize the window to see the overlay scale with the picture. |
| `test/noise_test` | A flat mid-grey picture at 30 fps with `NoiseFilter` applied to every frame, enabled at the player's default strength (20). Its Up / Down keys work the same way as in the player. With nothing else in the picture, you see exactly the noise the player would add. **Up** / **Down** change the strength in steps of 5. The window title shows the current value. |

Both quit with `q` or `Esc`. They use the player's own `Overlay` and `NoiseFilter` classes, so what they show is what the player draws. `noise_test` also goes through the same steps as the player: a YUV 4:2:0 `AVFrame`, then `apply()`, then an SDL YUV texture.

Both the player and `overlay_test` set up elements with `Overlay::add()`, so a change to an element's look in `overlay.cpp` shows in both.

## Shutting down

The tricky part of shutting down is that the decoder thread may be stuck inside `av_read_frame`, waiting for network data that may never come. `StreamDecoder::stop()` handles this with its `quit_` flag:

```mermaid
sequenceDiagram
    participant U as User
    participant W as Main thread (main.cpp)
    participant D as Decoder thread (run)
    participant F as libavformat

    U->>W: close window / q / Esc / Ctrl+C
    W->>W: leave the display loop
    W->>D: decoder.stop() sets quit_ = true
    Note over D,F: Decoder thread is blocked waiting for data
    F->>F: calls interrupt_cb() periodically
    F-->>D: interrupt_cb returns 1, so the read is aborted
    D->>D: loop sees quit_, thread exits
    W->>D: stop() joins the thread
    W->>W: print frame stats, free SDL resources
    Note over W: StreamDecoder destructor frees FFmpeg resources
```

`interrupt_cb` is registered on the format context, with the `StreamDecoder` as its argument. libavformat calls it regularly while it waits on the socket, and the wait is aborted as soon as it returns 1.

SDL turns `Ctrl+C` (SIGINT) and SIGTERM into a quit event, so these also shut the player down cleanly.

UDP has no "end of stream". If the sender stops, the last frame stays on screen and the player keeps listening. When the sender starts again, the video continues from its next keyframe, without restarting the player. (With a `tcp://` URL, the decoder thread instead ends when the connection closes, and the last frame stays on screen until you close the window, as with ffplay.)

On exit the player prints a line like this:

```
Frames shown: 118, dropped to keep latency low: 0
```

A steadily growing "dropped" count means the display cannot keep up with the stream's frame rate.

## What the sender needs to do

1. **Send raw H.264 to the player's IP address**, on UDP port 5000. `sender.cpp` takes the address on its command line. With other senders, use `-o udp://<receiver-ip>:5000` in `rpicam-vid`, or `-f h264 "udp://<receiver-ip>:5000?pkt_size=1400"` in `ffmpeg`. Datagrams of about 1400 bytes fit in one network packet, so a lost packet loses only a small piece of a frame.
2. **Send keyframes regularly, with the stream headers.** The player usually starts in the middle of the stream. It can only begin decoding at a keyframe that comes with the stream headers (SPS/PPS), and a lost datagram damages the picture until the next keyframe. With `nobuffer`, the packets read during stream detection are also thrown away:

```mermaid
gantt
    title What happens after the player starts
    dateFormat X
    axisFormat %s
    section Stream
    Frames before a keyframe, or read during detection (cannot be decoded) :crit, 0, 30
    Next keyframe :milestone, 30, 30
    Frames decode and display :done, 30, 60
```

The time until the picture appears, and until it recovers after a loss, depends on the keyframe interval. `sender.cpp` sends a keyframe every 30 frames (1 second) and repeats the stream headers with each one, so it needs no extra setup. The `ffmpeg` sender in the README uses `-g 30`, a keyframe every second at 30 fps. Without it, libx264 sends one only every 250 frames, which means about 8 seconds of black window. With `rpicam-vid`, the `--intra` option sets the keyframe interval. `--inline` makes it send the stream headers (SPS/PPS) with every keyframe, which the decoder needs when it joins mid-stream.

## Limitations

- **Video only.** Audio streams are ignored.
- **No timing.** Frames are shown when they arrive, not at their timestamps. If the network delivers frames in bursts, playback will be uneven rather than delayed. This is deliberate for a live camera.
- **Lost datagrams damage the picture.** UDP does not resend lost data. On a weak Wi-Fi link, parts of the picture can be wrong until the next keyframe, at most 1 second with `sender.cpp`. In exchange, a loss never delays the video, as it would with TCP.
- **One stream per port.** If two senders send to the same port, their datagrams mix and the picture breaks up.
