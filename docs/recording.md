# Video recording and camera inputs

The SourceCam PoE Ethernet tools use Python's standard library. Run the examples from the repository root, replacing `192.168.1.50` with the address from the camera's boot log. Use a trusted network because the camera's HTTP endpoints are unauthenticated. [Firmware and console setup](firmware.md)

## First image over PoE

Send `mode ethernet` on the USB-C console for JPEG snapshots and browser preview. In this mode, open `http://CAMERA_IP:81/stream` to view MJPEG. The `/health` endpoint reports settings and counters.

```sh
python host/robotcam.py snapshot http://192.168.1.50 --guard-ms 100 --output captures
python host/robotcam.py clock http://192.168.1.50
```

The snapshot command saves a JPEG with embedded metadata and a matching JSON file. To use a fresh snapshot after a robot move, wait for the arm to settle and qualify the guard interval against the sensor readout. [Snapshot timing](bench.md#fresh-snapshots-for-a-fixed-workspace)

## Record video for robot learning

Send `mode record` in the USB-C console. The camera reboots in the 1280 × 960 H.264 mode with a 30 fps sensor setting. Use `mode h264` to select the 1080p H.264 mode.

```sh
python host/robotcam.py record http://192.168.1.50 --frames 1800 --output captures/workspace-run
```

Choose a new output directory for each run. `video.h264` holds the compressed video and `frames.jsonl` records each frame's camera and PC times. `summary.json` reports the observed frame rate and frame ID gaps. For live TCP viewing, open `http://CAMERA_IP:81/video.h264` with an Annex-B capable decoder.

## Record H.264 over UDP

In `mode record` or `mode h264`, use the RTP receiver to record over UDP. The camera serves one video client at a time.

```sh
python host/rtp.py http://192.168.1.50 --frames 1800 --output captures/workspace-udp
```

The RTP recorder saves the same video and index, plus `rtp.json` with packet and recovery counts. It opens an HTTP session and receives standard H.264 RTP packets. After a packet loss, it discards incomplete pictures and resumes at a complete keyframe. [RTP setup and recovery](protocol.md#h264-over-rtpudp)

## Use frame times with robot data

The recorded device time marks the completion of the sensor frame transfer. The LED test estimates the offset to the exposure midpoint at a selected image row. Pass `--calibration path/to/calibration.json` to either recorder to add the estimated exposure time to each frame record. Match the calibration to the recording mode and exposure setting. Measure camera-to-robot clock alignment before pairing frames with joint positions. [LED calibration procedure](bench.md#calibrate-exposure-timing-with-an-led) · [Timing metadata](protocol.md#frame-metadata)

## Use a webcam, network camera or recording

The optional OpenCV capture tool accepts a webcam, video file, RTSP or HTTP stream, or JPEG endpoint. Use the stream URL supported by that camera and the PC's OpenCV backend.

```sh
python -m pip install -r host/requirements-capture.txt
python host/capture.py --webcam 0
python host/capture.py --video recording.avi --frames 3
python host/capture.py --stream rtsp://camera.local/live --frames 3
python host/capture.py --snapshot "http://CAMERA_IP/snapshot?guard_ms=100"
```

The last command uses SourceCam PoE in Ethernet MJPEG mode. Use `/test.jpg` for the board diagnostic. The tool saves a JPEG and JSON, preserving the original JPEG bytes and embedded Source Robotics time record when available. It timestamps host receipt or decode completion. Per-frame device timing is `null` for ordinary video frames and unmarked JPEGs. [OpenCV video capture](https://docs.opencv.org/4.x/d8/dfe/classcv_1_1VideoCapture.html) · [Python performance counter](https://docs.python.org/3.11/library/time.html#time.perf_counter_ns)

## SourceCam PoE as a USB webcam

Qualify the USB power circuit and host-VBUS sensing before selecting `mode usb`. The firmware advertises 1920 × 1080 MJPEG at 30 fps to a UVC viewer. To preserve the camera's embedded metadata, read raw JPEG packets on Linux. [USB power requirements](hardware.md#required-usb-conversion) · [USB bench checks](bench.md#usb-mode-after-power-rework)

```sh
python -m pip install -r host/requirements-usb.txt
python host/robotcam.py usb --device /dev/video0 --frames 60
```
