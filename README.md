# WebcamOverLAN
Simple application to stream the webcam over the Local Network using GStreamer on Linux

## Building
To build the application, run: 
```
g++ main.cpp -o a.out `pkg-config --cflags --libs gstreamer-1.0`
```
## Run
Call the executable, passing as the command line argument the IP which will receive the stream
```
./a.out 127.0.0.1
```

## Low-latency TCP player
`player.cpp` is a C++ equivalent of:
```
ffplay -fflags nobuffer -flags low_delay -framedrop -probesize 32 -analyzeduration 0 tcp://192.168.92.110:5000
```

See [PLAYER.md](PLAYER.md) for an explanation of how it works.

### Dependencies (Ubuntu/Debian)
```
sudo apt install build-essential pkg-config libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libsdl2-dev
```

### Building
```
g++ -std=c++17 player.cpp -o player `pkg-config --cflags --libs libavformat libavcodec libswscale libavutil sdl2` -pthread
```

### Run
Pass the stream URL as the command line argument (defaults to `tcp://192.168.92.110:5000`). Press `q` or `Esc` to quit.
```
./player tcp://192.168.92.110:5000
```

The player connects to the sender, so the sender must be listening. It must also send keyframes often (e.g. `-g 30`): with `nobuffer`, the picture only appears at the next keyframe after connecting. For example:
```
ffmpeg -f v4l2 -i /dev/video0 -c:v libx264 -preset ultrafast -tune zerolatency -g 30 -f mpegts "tcp://0.0.0.0:5000?listen=1"
```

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

**Send**
```
rpicam-vid -t 0 --nopreview --width 640 --height 480 --framerate 30 --codec h264 --inline --flush --listen -o tcp://0.0.0.0:5000
```

**Receive**
```
ffplay -fflags nobuffer -flags low_delay -framedrop -probesize 32 -analyzeduration 0 tcp://192.168.92.110:5000
```
