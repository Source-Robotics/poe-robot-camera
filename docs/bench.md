# Bench qualification

The board diagnostic can check PSRAM, Ethernet and audio before the sensor is connected. Record the board revision, lens variant, ribbon or adapter, firmware build, configuration, host OS and power source for each test. [Board diagnostic and results](../bench/board/README.md)

## First image over Ethernet

1. With power removed, verify CSI wiring and cable orientation against both modules. Start with PoE and use USB-C for the serial console. Waveshare documents simultaneous USB-C and PoE power for this board. Keep the USB-A source port clear during this test. [Waveshare FAQ](https://docs.waveshare.com/ESP32-P4-WIFI6-POE-ETH/FAQ)
2. Read the P4 chip revision with esptool, choose the matching pre-3 or revision-3 image, and flash through USB-C. Confirm PSRAM detection, OV5647 detection, the exact 1920×1080 RAW10 sensor mode, successful manual register writes and DHCP in the log. Confirm the first frame is emitted after the 30-frame warmup. If detection fails, debug power, clock, SCCB and pinout before changing timing values.
3. Check `/health`. Capture a snapshot using the host script. Confirm a valid JPEG decodes at 1920×1080 and its APP15 record agrees with HTTP frame/boot headers. Check that frame IDs and timestamps increase and that `dma_complete_us <= dequeue_us <= encode_done_us` for each frame.
4. Capture at least 10 minutes of MJPEG and an hour-long soak. Record actual capture cadence separately from delivered cadence, gaps, encode-time distribution, free PSRAM and errors. Include a detailed scene that maximizes JPEG size. Confirm the bounded encoded slot is large enough and there is no progressive memory loss.
5. Stop/restart the receiver, throttle its link and unplug/reconnect Ethernet. Control requests should stay responsive while streaming. Slow viewers may skip frame IDs, but must never see torn or overwritten JPEG data. Verify a timeout closes the failed stream. Test restart after a brownout and DHCP renewal.
6. Type a UART command slowly in fragments, then send a newline. It must execute once as a complete line. Check CR, LF and CRLF, persistent mode selection and the stock configuration's refusal of `mode usb`.

## Fresh snapshots for a fixed workspace

Wait for the robot controller's measured settled state on the host. Then request a snapshot with a guard covering exposure and rolling-shutter readout, initially 100 ms. Embedded DMA completion must be later than request receipt plus guard. This condition alone does not prove exposure started after the robot settled.

Film a timed LED/display or use a strobe and scope/logic analyzer to establish how sensor exposure/readout relates to the DMA-completion event. Repeat across the image because rolling-shutter rows expose at different times. Measure sensor mode, actual exposure setting and fixed exposure-to-DMA offset and its variation. Increase the guard based on measured worst case. Check camera intrinsics and distortion, then calibrate image-to-workspace coordinates with a known target over the entire useful area. Run perception against recorded images before integrating pick decisions.

`/clock` gives an estimate only. To fuse frames with moving robot feedback, independently measure host/robot/device clock offsets and drift, network asymmetry, timestamp error, capture-to-host latency and jitter. Report distributions and worst cases under CPU/network load. Do not label this implementation PTP synchronized or accurate to 1 ms. Consider a global-shutter, hardware-trigger camera if moving scenes require an exposure guarantee this module cannot provide.

## H.264 mode

Select `mode h264` via UART, reconnect the receiver at `http://CAMERA_IP:81/video.h264`, and use an Annex-B capable decoder. Check first-decoded IDR, SPS/PPS presence, 1920×1080 dimensions, metadata SEI/frame association, actual cadence and target bitrate. Slow and disconnect the receiver: raw inputs can be skipped before encoding, but no encoded P-frame may disappear from a continuing connection. Reconnect must wait for an IDR; after an encoding failure or restart, discard the prior decoder session. Snapshots must return 409 in this mode. Return with `mode ethernet`.

## Recording mode on the bench

Select `mode record` and confirm that `/health`, the saved frame records and the decoded video agree on the image size. Use `host/robotcam.py record` to save a continuous two-minute sample. Decode all recorded frames, compare their count with the frame records, and inspect gaps in both frame IDs and sensor timestamps. Repeat with representative workspace motion and single-cable PoE. Estimate DMA-to-host delivery time with clock samples taken around the recording. Measure exposure-to-host timing separately with a visible timed source before comparing live-control latency across camera models.

## Calibrate exposure timing with an LED

With PoE and USB-C disconnected, wire GPIO20 (pin 14 on the 40-pin header) through a 330 Ω resistor to a red LED's anode. Connect its cathode to GND (pin 13). Put a matte white patch lit by the LED near the center of the camera's image. The test samples a horizontal strip, so make the lit area wide enough to cross the strip.

Flash the build for the board's silicon revision and select `mode record` at the USB-C console. Use the fixed exposure setting you intend to record with. Install the host dependencies and run the calibration over Ethernet, substituting the camera's address.

```powershell
python -m pip install -r host/requirements-capture.txt
python host/calibrate_led.py capture http://192.168.1.50 --output captures/led-timing
```

The test captures about 24 seconds at 30 fps. It saves the H.264 video, frame index and `led_edges.json` in the same folder, then fits the delay from exposure midpoint to DMA completion in `calibration.json`. The default strip is the center 96 pixels of the middle row. If the light falls elsewhere, refit the saved run with the strip's starting X, row Y and width in pixels.

```powershell
python host\calibrate_led.py fit captures\led-timing --roi 608 480 64 --output captures\led-timing\alternate-calibration.json
```

The fit reports the observed interval from the sampled flashes, transition counts and contrast. Repeat the test to check repeatability. Use the report with the same camera, resolution and fixed exposure setting. Each row of the next recording's `frames.jsonl` will also include `estimated_exposure_mid_us` on the camera clock and `exposure_row`.

```powershell
python host\robotcam.py record http://192.168.1.50 --calibration captures\led-timing\calibration.json --output captures\workspace-run
```

The calibrated time describes one image row. Apply a separate camera-to-robot clock alignment when pairing frames with joint positions.

## USB mode, after power rework

1. Qualify every power-path item in [hardware.md](hardware.md), including unpowered backfeed, USB-only, PoE-only and supply transitions, VBUS levels, startup current, host budget and inrush. Check that host VBUS reads low with PoE on but the host unplugged. The compile-check GPIO is not approved wiring.
2. Configure the real VBUS GPIO and rework flag, rebuild, flash via USB-C, select `mode usb` and connect the designed USB device adapter. Confirm high-speed enumeration, UVC descriptors, a single MJPEG 1920×1080 30 fps mode and successful format negotiation on each intended Windows/Linux host. Nominal descriptors do not establish a sustained 30 fps rate.
3. Open/close multiple viewer applications in sequence. Check USB disconnect/reconnect, suspend/resume and transfer failure recovery. Measure current before configuration and in suspend. Low-power USB suspend is currently unimplemented; bus-powered compliance is an open item.
4. On Linux, capture raw packets using `host/robotcam.py usb`. Compare APP15 records and sequence gaps against Ethernet behavior. Confirm no copy-after-release or transfer-buffer corruption with high-detail scenes and a slow host. Windows viewer operation and Linux raw metadata access are separate checks.
5. Test `mode auto` from cold boot with host present/absent. It samples VBUS once. Unplugging USB while running does not switch to Ethernet. Verify PoE-powered USB does not attach until host VBUS is present and detaches when it disappears.

## Evidence and acceptance

Save captures, JSON records, scope traces, current measurements and a result table with pass/fail and observed bounds. Failed checks must stay visible; a compiled image is not hardware acceptance. Set target latency, frame rate and timing accuracy from the robotic task, then compare measurements to those targets before using vision to make motion decisions.
