# Prototype protocol v1

All endpoints are local-network, unauthenticated development interfaces. The camera firmware does not command the robot.

## Frame metadata

A 64-byte record in network byte order:

| Offset | Type | Meaning |
|---|---|---|
| 0 | 8 bytes | ASCII `SRCAM001` |
| 8 | u16 | Record version, 1 |
| 10 | u16 | Flags: bit 0 DMA-completion valid; bit 1 manual settings; bit 2 clocks unsynchronized; bit 3 exposure uncalibrated |
| 12 | u32 | Record length, 64 |
| 16 | u64 | Random boot ID |
| 24 | u64 | Capture frame ID |
| 32 | u64 | DMA-completion ISR timestamp, microseconds since boot; zero if unavailable |
| 40 | u64 | Capture dequeue time, microseconds since boot |
| 48 | u64 | Hardware encode completion observed by task, microseconds since boot |
| 56 | u32 | Manual exposure setting rounded to sensor lines, microseconds; zero if automatic/unknown |
| 60 | u16 | Image width |
| 62 | u16 | Image height |

JPEG inserts this record as APP15 immediately after SOI. Ordinary JPEG/UVC viewers ignore the marker. A raw MJPEG receiver can recover it exactly, without pairing an independent telemetry stream to frames by arrival time. H.264 carries the record in a `user_data_unregistered` SEI with UUID `53524341-4d45-5241-5449-4d4530303031`; emulation-prevention bytes are applied to its RBSP. An ordinary decoder ignores it.

`dma_complete_us` is the frame-buffer completion event. A small, documented patch in the pinned esp_video component calls the application from the completion ISR, before the buffer is made available to the capture task. The [LED test](bench.md#calibrate-exposure-timing-with-an-led) measures a separate host-side exposure offset. The wire metadata continues to carry the original device timestamp.

## Ethernet

Control server: TCP port 80. Stream server: TCP port 81, separate from control so a streaming connection does not occupy the control handler.

Both servers enable `TCP_NODELAY` so short HTTP headers and video chunk terminators can reach the PC promptly.

- `GET /health`: JSON mode, dimensions, uptime, counts, timestamp semantics and synchronization state. `exposure_setting_us` is the rounded setting in the last encoded frame. `gain_setting_x16` reports fixed analogue gain in units of 1/16 and is zero in automatic mode.
- `GET /snapshot?guard_ms=100`: MJPEG mode only. Wait for a frame captured after the request plus guard; timeout 3 seconds. Guard range 0..2000 ms. Returns `image/jpeg` with embedded metadata and `X-Frame-Id`, `X-Boot-Id`, `X-DMA-Complete-Us` headers. Boot IDs distinguish resets. No frame cached before the request is returned.
- `GET /clock`: JSON receive/send device monotonic times for a host round-trip clock estimate. Network asymmetry remains unknown; this is **not PTP**.
- `POST /calibration/led` with an empty body starts 100 timed GPIO20 switches in Ethernet H.264 mode with fixed exposure. It returns `boot_id`, `run_id` and `status`. A concurrent start receives 409. The test ends with the LED off.
- `GET /calibration/led` reports the latest run. A complete run adds an `edges` array with `before_us`, `after_us` and `on` for each switch. Both timestamp bounds use the same device timer as `dma_complete_us`.
- `GET :81/stream`: multipart MJPEG in MJPEG mode. Each part has Content-Length and frame ID; intermediate frames may be skipped.
- `GET :81/video.h264`: Annex-B H.264 in `mode h264` (1920 × 1080) or `mode record` (1280 × 960), with metadata SEI. One client. Each HTTP chunk holds one encoded frame and its metadata. The stream waits for an IDR at startup, sends published frames in order and skips capture frames before encoding when the bounded output queue fills. A failed send closes the stream and requires a new decoder session.

### H.264 over RTP/UDP

1. Bind a UDP receive socket and open `GET :81/video.rtp?port=<udp-port>` in either H.264 mode. Keep the TCP connection open to own the video session. TCP and UDP share one video slot.
2. Read the JSON response with `boot_id`, `ssrc` and `source_port`. From the bound UDP socket, send the SSRC as four big-endian bytes to that port on the camera within two seconds. The camera sends video to the HTTP peer's address and the requested UDP port after that reply.
3. Receive RTP v2 packets with payload type 96, a 90 kHz timestamp from DMA completion plus a session offset, and a 16-bit sequence number that wraps. Each packet carries up to 1,200 bytes including its RTP header. Small H.264 NAL units get one packet, and larger ones use FU-A fragments. All pieces of a picture share a timestamp. The last packet of each picture has the marker bit set. [RFC 6184](https://www.rfc-editor.org/rfc/rfc6184.html)
4. Close the TCP connection to end the stream. Its keepalive lets the camera reclaim the slot if a client disconnects unexpectedly.

The first NAL carries the same metadata SEI as TCP. Use it for frame IDs and calibrated exposure timing. `host/rtp.py` records complete pictures in arrival order with no reorder delay or retransmission. After loss it discards incomplete pictures and waits for a complete IDR with parameter sets before delivering video again. The overhead camera's `/clock` endpoint remains available during a video session.

## Audio over Ethernet

TCP port 82 serves audio independently of the video and control handlers. It serves one request at a time in either Ethernet mode and in the RAM board diagnostic.

- `GET :82/health` returns the boot ID, the mic's `armed` state, `speaker_armed`, the shared PCM format and the duration limits.
- `GET :82/audio.wav?duration_ms=1000` reads a fresh clip. Duration is an integer from 100 to 5000 ms and defaults to 1000 ms. The response is `audio/wav` with 16 kHz, 16-bit little-endian mono PCM and `Cache-Control: no-store`. The server returns 400 for an invalid duration, 403 while disarmed and 503 when capture fails.

The board starts disarmed. Send `mic on` over the programming UART to allow requests, `mic off` to disarm, and `mic status` to read the current state. Arming lasts for the current boot. The codec and I²S capture run only for a clip, whose buffer fits within 160,044 bytes of PSRAM.

The WAV response sends `X-Boot-Id`, `X-Audio-Read-Start-Us` and `X-Audio-Read-End-Us`. These device-clock times bracket task reads from the DMA buffers. Relating PCM sample times to the image exposure requires separate calibration.

- `POST :82/speaker.wav` accepts a complete canonical WAV with `Content-Type: audio/wav`. Use a 44-byte PCM header, signed little-endian 16 kHz, 16-bit mono samples and up to 160,000 bytes of PCM. The service validates the upload before enabling the amplifier and replies with `samples_played`, `sample_rate_hz` and `boot_id` after playback drains. It sends HTTP 403 while disarmed or after cancellation, 400 for an invalid WAV, 413 above the byte limit, 415 for the wrong content type, 408 for a timed-out upload and 503 for a device failure.

Send `speaker on` to arm playback for the current boot, `speaker status` to check its state and `speaker off` to disarm it and stop playback. The amplifier stays off between clips. A fixed −18 dB DAC setting, short fades and leading and trailing silence limit the output level and reduce transients. The speaker and microphone share the same I²S peripheral and run one request at a time.

## Programming UART

USB-C remains the programming/debug UART. Send one command per line at 115200 baud:

- `mode auto`, `mode ethernet`, `mode usb`, `mode h264`, `mode record` select the boot mode in NVS and reboot the camera. `mode record` requires `ROBOTCAM_RECORDING`.
- `status`: log the current mode and statistics.

In auto mode, the configured host-VBUS input is sampled at boot; high selects USB, low selects Ethernet MJPEG. With sensing disabled, auto selects Ethernet. No firmware switches the stock USB-A 5 V output off: the stock enable is hard-wired.

## Capture pipeline

Capture uses three DMA buffers and hardware encoding. The capture task holds a raw buffer until the encoder releases it. Three reference-counted encoded slots bound memory use. Slow MJPEG viewers may skip frames. H.264 backpressure skips raw inputs before encoding to preserve the reference frames needed by the decoder. H.264 encoding runs when a client is connected.

The USB adapter uses a separate transfer buffer. It encodes in response to bounded requests from the USB callback, so it stops encoding when the host stops requesting frames. See the [upstream driver notes](../vendor/README.md#usb_device_uvc) for buffer ownership and resume behavior.

## USB

UVC advertises only the configured 1920x1080 30 fps MJPEG mode. Driver/host compatibility and sustained rate require bench validation. Frame timestamps refer to the same device clock as the embedded JPEG record. A stock viewer displays video; precise metadata access requires a receiver that preserves compressed JPEG packets. `host/robotcam.py usb` uses PyAV's Linux V4L2 backend for that purpose. USB arrival timestamps alone are not exposure timestamps.
