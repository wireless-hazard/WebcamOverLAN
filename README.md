# WebcamOverLAN
Simple applications to stream a camera over the Local Network on Linux

| File | What it is |
|---|---|
| `main.cpp` | Webcam sender over UDP using GStreamer (build and run steps below) |
| `sender/` | Low-latency Raspberry Pi camera sender over UDP (`sender.cpp` and its `Makefile`), see [Raspberry Pi camera sender](#raspberry-pi-camera-sender) and [SENDER.md](SENDER.md) |
| `player/` | Low-latency player for the UDP stream, see [Low-latency player](#low-latency-player) and [PLAYER.md](PLAYER.md) |

For the lowest latency, run the sender from `sender/` on the Raspberry Pi and the player from `player/` on the receiving computer.

## Building
To build the GStreamer application (`main.cpp`), run: 
```
g++ main.cpp -o a.out `pkg-config --cflags --libs gstreamer-1.0`
```
## Run
Call the executable, passing as the command line argument the IP which will receive the stream
```
./a.out 127.0.0.1
```

## Low-latency player
The player in the `player/` folder is a C++ equivalent of:
```
ffplay -fflags nobuffer -flags low_delay -framedrop -probesize 32 -analyzeduration 0 -f h264 udp://0.0.0.0:5000
```
It listens on UDP port 5000 for the raw H.264 stream that `sender.cpp` sends.

See [PLAYER.md](PLAYER.md) for an explanation of how it works.

Its code is split into `main.cpp` (window and display loop), `decoder.cpp`/`decoder.hpp` (network and decoding), `overlay.cpp`/`overlay.hpp` (graphics drawn on top of the video: a red dot in the middle and/or a security-camera style date and time, off unless `--overlay` is given) and `noise.cpp`/`noise.hpp` (random noise on the video, off unless `--noise` is given, see below).

### Dependencies (Ubuntu/Debian)
```
sudo apt install build-essential pkg-config libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libsdl2-dev
```

### Building
```
cd player
make
```
This builds the `player` binary inside the `player/` folder. `make clean` removes the build outputs.

To see the overlay and the noise on their own, without a stream, build the test programs in `player/test/`:
```
make tests
./test/overlay_test   # the overlay (red dot and date/time) over a checkerboard, at 640x480
./test/noise_test     # the noise on a grey picture at 640x480, 30 fps (Up/Down: strength)
```

### Run
From the `player/` folder, run it with no arguments to listen on UDP port 5000. Press `q` or `Esc` to quit.
```
./player
```
To use another port, or another kind of stream, pass its URL. Other FFmpeg URLs work too, such as `tcp://HOST:PORT` to connect to a TCP sender:
```
./player udp://0.0.0.0:6000
```

To add random noise to the video, use `--noise` (strength 20) or `--noise=STRENGTH` (0 to 255). While it plays, **Up** / **Down** change the strength in steps of 5. The window title shows the current value. See [PLAYER.md](PLAYER.md#noise) for details.
```
./player --noise=40
```
The overlay is hidden by default. Choose what to draw with `--overlay=LIST`, a comma-separated list of:
- `dot`: a red dot in the middle (also what `--overlay` alone shows)
- `datetime`: the current date and time in the top-left corner, like a security camera

`--no-overlay` hides it explicitly.
```
./player --overlay=dot,datetime
```
`./player --help` lists all options.

The sender sends to the player's IP address, so start them in any order: the picture appears at the first keyframe the player receives. The sender must send keyframes often (e.g. `-g 30`), with the stream headers repeated at each one. Use the [Raspberry Pi camera sender](#raspberry-pi-camera-sender) below, or on a PC with a USB webcam:
```
ffmpeg -f v4l2 -i /dev/video0 -c:v libx264 -preset ultrafast -tune zerolatency -g 30 -f h264 "udp://<receiver-ip>:5000?pkt_size=1400"
```

## Raspberry Pi camera sender
The sender in the `sender/` folder (`sender.cpp`) is a C++ equivalent of:
```
rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 --codec h264 --inline --flush -o udp://<receiver-ip>:5000
```
It captures 640x480 at 30 fps from the Pi camera (e.g. the OV5647) with libcamera, encodes it to H.264 with the Pi's hardware encoder, and sends it over UDP to the receiving computer, on port 5000. It is meant for a Raspberry Pi Zero 2 W running Raspberry Pi OS Bookworm.

See [SENDER.md](SENDER.md) for an explanation of how it works.

It differs from the `rpicam-vid` command in one way: it sends a keyframe every second, so the player shows a picture quickly, and recovers quickly when datagrams are lost.

UDP has no connection: the sender streams to the receiver's address from the start, whether or not the player is running, and never waits for it. A lost datagram damages the picture until the next keyframe, instead of delaying it as TCP would.

### Dependencies (on the Raspberry Pi)
```
sudo apt update
sudo apt install g++ make pkg-config libcamera-dev
```

### Building (on the Raspberry Pi)
```
cd sender
make
```
This builds the `sender` binary inside the `sender/` folder. `make clean` removes the build outputs.

### Run
On the Raspberry Pi, from the `sender/` folder, pass the IP address (or host name) of the receiving computer, and optionally a port (default 5000):
```
./sender <receiver-ip>
./sender 192.168.92.50 5000
```
On the receiving computer, from the `player/` folder (or use the `ffplay` command below):
```
./player
```
They can be started in any order, and either can be restarted while the other keeps running. Stop the sender with `Ctrl+C`.

If the receiving computer has a firewall, it must allow incoming UDP on port 5000 (for example `sudo ufw allow 5000/udp`).

If it fails to start:
- `No camera found`: check the ribbon cable. `rpicam-hello --list-cameras` should list the camera.
- `Camera is busy`: another program (e.g. `rpicam-vid`) is using the camera. Stop it first.
- `Cannot open encoder /dev/video11`: your user must be in the `video` group (`sudo usermod -aG video $USER`, then log in again).

## Sending and receiving over the network using UDP
The temporary pipeline using gst-launch to send and receive data over the network are:

**Send**:
```
gst-launch-1.0 -v v4l2src ! "video/x-raw,framerate=30/1" ! videoconvert ! videoscale ! "video/x-raw, width=240, height=240" ! rtpvrawpay ! udpsink host=127.0.0.1 port=5200
```

**Receive**:

*This will vary according with your webcam
```
gst-launch-1.0 udpsrc address=127.0.0.1 port=5200 caps = "application/x-rtp, media=(string)video, clock-rate=(int)90000, encoding-name=(string)RAW, sampling=(string)YCbCr-4:2:2, depth=(string)8, width=(string)640, height=(string)480, colorimetry=(string)SMPTE240M, payload=(int)96" ! rtpvrawdepay ! videoconvert ! queue ! autovideosink
```

### Sending and receiving over the network using UDP with H264 enconding

**Send**
```
gst-launch-1.0 -v v4l2src ! videoconvert  ! "video/x-raw, framerate=30/1" ! openh264enc ! h264parse ! video/x-h264,stream-format=byte-stream ! udpsink host=127.0.0.1 port=5200
```

**Receive**
```
gst-launch-1.0 udpsrc address=127.0.0.1 port=5200 ! h264parse ! openh264dec ! videoconvert ! queue ! autovideosink
```

#### **Alternative way**
**Send**
```
gst-launch-1.0 -v v4l2src ! videoscale ! "video/x-raw, width=240, height=240" ! videoconvert ! x264enc tune=zerolatency bitrate=500 speed-preset=superfast ! rtph264pay ! udpsink port=5000 host=127.0.0.1
```

**Receive**
```
gst-launch-1.0 -v udpsrc port=5000 ! "application/x-rtp, media=(string)video, clock-rate=(int)90000, encoding-name=(string)H264, payload=(int)96" ! rtph264depay ! h264parse ! decodebin ! videoconvert ! autovideosink sync=false
```
### Using ffmpeg/rpicam-vid with the OV5647 unicam
These are the commands that [`sender.cpp`](#raspberry-pi-camera-sender) and the [player](#low-latency-player) replace. The two pairs can be mixed, e.g. `sender.cpp` with `ffplay`.

**Send** (on the Pi, to the receiving computer's IP address)
```
rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 --codec h264 --inline --flush -o udp://<receiver-ip>:5000
```

**Receive**
```
ffplay -fflags nobuffer -flags low_delay -framedrop -probesize 32 -analyzeduration 0 -f h264 udp://0.0.0.0:5000
```

The earlier TCP version, where the Pi listens and the receiver connects to it, also works with the player:
```
rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 --codec h264 --inline --flush --listen -o tcp://0.0.0.0:5000
./player tcp://192.168.92.110:5000
```
