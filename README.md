# WebcamOverLAN

Low-latency streaming of a Raspberry Pi camera to a Linux computer over the local network.

```mermaid
flowchart LR
    subgraph Pi["Raspberry Pi (sender/)"]
        CAM["Pi camera"] --> ENC["Hardware<br/>H.264 encoder"]
    end
    subgraph PC["Linux computer (player/)"]
        DEC["H.264 decoder"] --> WIN["Window<br/>+ overlay / noise"]
    end
    ENC -- "raw H.264 over UDP, port 5000" --> DEC
```

| Folder | What it is | How it works |
|---|---|---|
| [`sender/`](sender/) | Captures 640x480 at 30 fps from the Pi camera, encodes it to H.264 with the Pi's hardware encoder and sends it over UDP | [SENDER.md](SENDER.md) |
| [`player/`](player/) | Receives the stream and shows it in a window as soon as each frame arrives, with an optional overlay (dot, date and time) and noise | [PLAYER.md](PLAYER.md) |

## Quick start

1. On the **Raspberry Pi**, build the sender and start it with the IP address of the receiving computer:
   ```
   cd sender
   make
   ./sender 192.168.92.50
   ```
2. On the **receiving computer**, build the player and start it:
   ```
   cd player
   make
   ./player
   ```

They can be started in any order. The picture appears within about a second, at the next keyframe. Stop either one with `Ctrl+C`. In the player, `q` or `Esc` also quit.

The packages needed to build each one are listed below.

## Sender (`sender/`)

The sender is a C++ equivalent of:
```
rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 --codec h264 --inline --flush -o udp://<receiver-ip>:5000
```
The only difference is that it sends a keyframe every second. The player can then start showing the picture quickly, and recovers quickly when network packets are lost.

It is written for a **Raspberry Pi Zero 2 W** running Raspberry Pi OS Bookworm, with a Pi camera such as the OV5647. Pi 1–4 have the same hardware encoder, so it should work on them too (not tested). The Pi 5 has no hardware H.264 encoder, so the sender won't work there.

### Dependencies (on the Raspberry Pi)
```
sudo apt update
sudo apt install g++ make pkg-config libcamera-dev
```

### Building
```
cd sender
make
```
This builds the `sender` binary inside the `sender/` folder. `make clean` removes the build outputs.

### Running
From the `sender/` folder, pass the IP address (or host name) of the receiving computer, and optionally a port (default 5000):
```
./sender <receiver-ip> [port]
./sender 192.168.92.50
./sender 192.168.92.50 6000
```
It streams until stopped with `Ctrl+C`. The size, frame rate, keyframe interval and bitrate are constants at the top of `sender/sender.cpp`. Change them there and run `make` again.

### If it fails to start
- `No camera found`: check the ribbon cable. `rpicam-hello --list-cameras` should list the camera.
- `Camera is busy`: another program (e.g. `rpicam-vid`) is using the camera. Stop it first.
- `Cannot open encoder /dev/video11`: your user must be in the `video` group (`sudo usermod -aG video $USER`, then log in again).
- `Cannot find receiver`: the IP address or host name is wrong, or the name cannot be looked up.

## Player (`player/`)

The player is a C++ equivalent of:
```
ffplay -fflags nobuffer -flags low_delay -framedrop -probesize 32 -analyzeduration 0 -f h264 udp://0.0.0.0:5000
```
It listens on UDP port 5000 and shows each frame as soon as it is decoded. If it falls behind, it skips frames rather than letting a delay build up.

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

### Running
From the `player/` folder:
```
./player [options] [url]
```

| Option | Effect |
|---|---|
| `url` | Stream to play. Default: `udp://0.0.0.0:5000` (UDP port 5000, any network interface). Other FFmpeg URLs work too, e.g. `udp://0.0.0.0:6000` or `tcp://HOST:PORT` |
| `--overlay[=LIST]` | Draw an overlay on the video. `LIST` is a comma-separated list of `dot` (a red dot in the middle) and `datetime` (the date and time in the top-left corner, like a security camera). `--overlay` alone means `dot`. Default: no overlay |
| `--no-overlay` | No overlay |
| `--noise[=STRENGTH]` | Add random noise to the video. `STRENGTH` is the largest brightness change, from 0 to 255 (default 20). Default: no noise |
| `-h`, `--help` | List the options |

| Key | Effect |
|---|---|
| **Up** / **Down** | Noise strength + / - 5 (with `--noise`). The window title shows the current value |
| **q** / **Esc** | Quit |

Examples:
```
./player                                  # plain video
./player --overlay=dot,datetime           # red dot and date/time
./player --noise=40                       # noise, strength 40
./player udp://0.0.0.0:6000               # another port
```

The date and time shown are the receiving computer's clock, not the time the Pi captured the frame.

### Trying the effects without a stream
The `player/test/` folder has two programs that show the overlay and the noise on their own, at 640x480, with no sender needed:
```
cd player
make tests
./test/overlay_test                 # dot and date/time over a checkerboard
./test/overlay_test datetime        # only the chosen elements (same names as --overlay)
./test/noise_test                   # the noise on a grey picture at 30 fps (Up/Down: strength)
```

## Network notes

- **Firewall.** The receiving computer must accept incoming UDP on the player's port, for example `sudo ufw allow 5000/udp`.
- **No connection.** The sender streams to the receiver's address from the start, whether or not the player is running. Either side can be restarted while the other keeps running, and the player picks the stream up at the next keyframe.
- **Lost packets.** UDP does not resend lost data. A lost packet damages part of the picture until the next keyframe, at most 1 second later, but never delays the video. On a weak Wi-Fi link, lowering the bitrate (`kBitrate` in `sender/sender.cpp`) can help.
- **One sender per port.** Two senders sending to the same port mix their streams and break the picture.

## Using other tools

The sender and player can each be swapped for a standard tool.

| Instead of | Use |
|---|---|
| The sender (Raspberry Pi) | `rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 --codec h264 --inline --flush --intra 30 -o udp://<receiver-ip>:5000` |
| The sender (PC with a USB webcam) | `ffmpeg -f v4l2 -i /dev/video0 -c:v libx264 -preset ultrafast -tune zerolatency -g 30 -f h264 "udp://<receiver-ip>:5000?pkt_size=1400"` |
| The player | `ffplay -fflags nobuffer -flags low_delay -framedrop -probesize 32 -analyzeduration 0 -f h264 udp://0.0.0.0:5000` |

Any of these senders must send keyframes often (`--intra 30`, `-g 30`), with the stream headers repeated at each one (`--inline`; libx264 does this by default). Otherwise the player has to wait a long time before it can show a picture.

The player can also play a TCP stream, where the Pi listens and the player connects:
```
rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 --codec h264 --inline --flush --listen -o tcp://0.0.0.0:5000    # on the Pi
./player tcp://<pi-ip>:5000                                                                                                      # on the receiving computer
```
