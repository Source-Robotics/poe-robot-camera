# SourceCam PoE

Record timestamped RGB video from a fixed overhead camera with one PoE cable. The reference build uses a Waveshare ESP32-P4-WIFI6-POE-ETH and an Innomaker OV5647 M12 FOV90.

**Bench-tested at 1280 × 960 and 30 fps over TCP and RTP/UDP** on ESP32-P4 revision 3.2. [Bench results](docs/validation.md#rtp-over-udp-bench-on-2026-12-10)

## Quick start

1. Assemble the camera and connect it to your PoE network. [Bill of materials](docs/bom.md) · [Assembly guide](docs/assembly.md)
2. Flash the firmware that matches your ESP32-P4 revision. [Build and flash](docs/firmware.md)
3. Send `mode record` in the USB-C console. After it reboots, replace the example IP with the address from the boot log.

```sh
python host/robotcam.py record http://192.168.1.50 --frames 1800 --output captures/demo
```

This records about one minute of H.264 video and saves a per-frame timestamp index.

## Guides

| Guide | What it covers |
|---|---|
| [Video and camera inputs](docs/recording.md) | TCP and UDP recording, JPEG snapshots, browser preview, and other cameras |
| [Microphone and speaker](docs/audio.md) | Record and play short WAV clips over Ethernet |
| [Timing and protocol](docs/protocol.md) | Frame metadata, [LED exposure calibration](docs/bench.md#calibrate-exposure-timing-with-an-led), and clock alignment |
| [Hardware and power](docs/hardware.md) | Mounting dimensions, PoE and USB webcam requirements |

Source Robotics code and documentation use MIT. [License](LICENSE) · [Upstream licenses](vendor/README.md) · [Changelog](CHANGELOG.md)
