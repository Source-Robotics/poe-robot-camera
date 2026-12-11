# Firmware preparation record

Date: 2026-11-27. This record covers source, build and deterministic native checks made before connecting the board. The [2026-12-05 board test](../bench/board/README.md#board-tested-on-2026-12-05) covers the connected board and PoE.

## Checks

| Check | Result |
|---|---|
| ESP-IDF v5.5.3, ESP32-P4 0.x/1.x profile | Built and linked; custom 4 MiB application partition fits |
| ESP-IDF v5.5.3, ESP32-P4 3.0+ profile | Built and linked; separate bootloader/application chip profile |
| USB/VBUS-enabled compile configuration | Built; example GPIO2 exercises the PHY B-valid mapping, not approved wiring |
| Final ELF timestamp hook | Strong application symbol linked; disassembly confirms the controller completion callback calls it |
| Resolved sensor/USB configuration | OV5647 RAW10 1920×1080 30 fps choice; UVC FHD30 MJPEG bulk over high-speed PHY; stock images retain the USB power gate |
| Native JPEG frame store / wire test | Pass: immutable held frames, three-slot exhaustion, release/reuse, timestamp freshness and timeout |
| Native H.264 frame store / wire test | Pass: queue-full backpressure before encoding, FIFO order, disconnect/reconnect ownership |
| Native actual UVC adapter | Pass with fake USB/RTOS: bounded demand, no repeated work for a stalled consumer, held-frame lifetime, suspend/resume without recommit, no old-frame replay after recommit |
| Python host tests | 9 tests pass: C-generated metadata/JPEG/SEI interoperability, corrupt/truncated inputs, split reads, embedded boundary, duplicate/oversized lengths, frame order/reboot, invalid times, URL construction and bounded randomized parser inputs |
| Source review | Explicit raw-buffer release after encoding; H.264 overflow resets rather than continuing broken references; USB zero frame-index/interval validation and rejected-transfer recovery; UART uses buffered blocking input |

Native tests compile the actual `main/frame_wire.c`, `main/frame_store.c` and `main/webcam.c` with MSVC `/std:c11 /W4 /WX`. Fake RTOS/USB functions exercise controlled schedules; they do not simulate DMA, real USB transactions, simultaneous cores or host compatibility. JPEG test vectors validate marker/metadata handling, not the camera's hardware encoder image quality.

`tools/verify_build.py` checks resolved Kconfig values and the final linked symbol/call. `tools/package.py` refuses a USB-enabled stock package and an uncommitted source tree, records revision limits and SHA-256 for every payload, and reopens the ZIP to verify serialized contents. Package manifests carry the exact source commit, image sizes and hashes; use them to identify a bench image. The compile-only USB image is not a delivered wiring-qualified release.

## Microphone checks on 2026-12-05

The native tests check duration limits and generate a WAV with the firmware serializer. The Python receiver decodes that WAV and rejects malformed audio, unexpected lengths and invalid timing headers. The full suite passed three native test runs and 15 Python tests.

The [RAM microphone test](../bench/board/README.md#onboard-microphone-tested-on-2026-12-05) captured real PCM and verified that repeated clips, disarming and the independent Ethernet endpoints work on revision 3.2. The camera firmware uses the same component and the CSI driver's I²C bus. Concurrent live sensor and audio capture still needs a bench test with the OV5647 fitted.

## Speaker checks on 2026-12-05

Native tests cover the WAV header, payload limits and the playback fades. Host tests check tone synthesis, WAV normalization, amplitude scaling, request format and acknowledgement validation. Three native runs and 17 Python tests passed.

The [RAM speaker check](../bench/board/README.md#speaker-bench-check-on-2026-12-05) exercised the I²S transmitter, Ethernet upload, cancellation and repeated playback on revision 3.2. The operator heard the 1.2-second tone through the connected speaker. Playback with the live CSI sensor remains on the camera bench.

## Live OV5647 bring-up on 2026-12-09

The revision 3.2 board booted the stock-power camera build from `d0dbe0cc`. A full 32 MiB backup of the installed flash was read and checked against the device-side digest before flashing. The serial log reported OV5647 ID `0x5647`, 32 MiB PSRAM and the ES8311 audio codec.

The PC decoded a 1920 × 1080 JPEG whose frame ID, boot ID and DMA timestamp agreed with the HTTP headers. It then received 300 consecutive MJPEG frames at 30.03 fps over about ten seconds. The camera recorded zero capture errors during the sample. The JPEG encode time was about 24.5 ms for this scene. The audio service answered on the same boot with both audio controls disarmed. The generic OpenCV input in `host/capture.py` also decoded three frames from the live URL.

The initial image was nearly black at 5 ms and 1× gain. At 20 ms and 4× gain it still averaged about 2 out of 255 in grayscale. A temporary build enabled the OV5647's internal color bars and verified the sensor register readback. The PC decoded the bars at 1920 × 1080 with grayscale levels from 0 to 254. This exercised the MIPI CSI, ISP, JPEG encoder and Ethernet path. [Espressif OV5647 driver](https://github.com/espressif/esp-video-components/blob/master/esp_cam_sensor/sensors/ov5647/ov5647.c)

With the color bars, the camera continued encoding at about 30 fps. The PC received 7.74 fps with 165 skipped frame IDs in the 60-frame sample. The test snapshot was 584 kB. The approximately 52–59 kB dark-scene frames put far less load on Ethernet. Measure the delivered rate again with a well-lit, representative workspace.

The original stock-power camera application was restored from a matching package hash and detected the sensor again. A visible scene and single-cable video still need a bench check with the lens uncovered and USB-C disconnected.

The three native test runs and 17 Python tests passed on the bench PC.

## Exposure and preview tuning on 2026-12-09

With the same workspace in view, the bench build read the OV5647 exposure, gain and frame timing registers and captured three JPEGs for each setting. The sensor reported 2,271 clocks per line and 1,199 lines per frame. The pinned driver's mode metadata listed 2,416 and 1,104. The firmware now uses the programmed register values with the nominal pixel clock when setting exposure.

| Approximate exposure at the sensor | Analogue gain | Hardware tone curve and demosaic | Median grayscale (0–255) | Pixels at or above 250 |
|---|---:|---|---:|---:|
| 4.7 ms | 1× | Off | 2 | 0.0% |
| 4.7 ms | 1× | On | 26 | 0.0% |
| 9.4 ms | 4× | On | 81 | 0.0% |
| 18.8 ms | 4× | On | 111 | 0.6% |
| Sensor auto at about 23.5 ms | 8× | On | 167 | 8.0% |

The fixed profile near 20 ms preserved more highlight detail on the bench. A later live snapshot showed legible label details on the workspace objects. The new-build defaults are 20 ms, 4× and hardware rendering. These figures describe a bench scene with its own lighting and distance. [Espressif ISP tuning guide](https://docs.espressif.com/projects/esp-techpedia/en/latest/esp-friends/solution-introduction/camera/isp-tuning.html)

The installed revision 3.2 build confirmed 19,994 µs (719 lines), 4× gain and the ISP settings at startup. The PC decoded a fresh 1080p JPEG after reboot. The three native test runs and 17 Python tests passed again.

## Ethernet delivery and guarded snapshot latency

The tuned MJPEG run received 90 frames at 10.49 fps and skipped 165 frame IDs while the board continued capturing and encoding at about 30 fps. A subsequent 30-snapshot sample had a 402 kB median JPEG and 95 ms median response-body transfer at the host. A 402 kB JPEG at 30 fps requires about 96 Mbit/s of image payload. This sample measured about 34 Mbit/s during the body transfer on the board's 100 Mbit/s link. The stream selects the newest completed JPEG after sending the prior one.

The same snapshot sample used a 100 ms freshness guard and measured 266 ms median, 269 ms p95 and 270 ms maximum from request to decoded 1080p image. This includes the guard, processing, transfer and host decoding. The timing starts at the HTTP request and the guard references DMA completion.

The hardware H.264 trial delivered and decoded 120 1080p frames at 26.78 fps with consecutive frame IDs over 4.44 seconds. Median encode time was 35.62 ms. The payload measured 22.96 Mbit/s with a 103 kB median frame. The configured 6 Mbit/s target needs further bitrate validation. The preview was restored to MJPEG with the original settings after the trial. The trial does not qualify run length, reconnect latency or sensor synchronization.

After USB-C was unplugged, the same MJPEG boot kept producing 1080p frames on PoE alone. The Windows serial device was absent throughout the check, uptime advanced, and zero new capture errors were recorded. The PC decoded a 332 kB snapshot and received 60 stream frames at 12.78 fps. The smaller JPEGs put less load on Ethernet than the earlier detailed-scene sample. This checks continued operation after the USB-C disconnect. A PoE-only cold start remains on the bench plan.

## Two-minute recording test on 2026-12-09

The revision 3.2 board booted `mode record`, selected the OV5647's binned 1280 × 960 format and read back 1,796 clocks per line and 1,639 lines per frame. The board used 20,006 µs exposure and 4× gain. The PC recorded and decoded all 3,600 frames in 119.93 seconds at 30.01 fps without frame ID gaps or new capture errors. Camera frame intervals stayed between 33.317 and 33.329 ms. PC arrival intervals were 34.8 ms at p95 and 61.9 ms at the longest interval.

Median encoding time was 19.8 ms. Clock samples before and after the run gave an estimated 25.8 ms upper limit at p95 from DMA completion to receipt of the complete compressed frame. Timing covers board processing and transfer. Exposure-to-host time and robot clock alignment remain separate measurements.

Video traveled over Ethernet with USB-C connected. This two-minute run used a dim, stationary bench scene. Repeat on PoE alone and with the intended lighting, field of view and workspace motion. Three native tests and 19 Python tests passed, including frame indexing and incomplete recording checks.

## LED exposure timing on 2026-12-10

With the LED in view, two Ethernet recordings each delivered 720 frames at 30.01 fps with zero frame ID gaps. The OV5647 ran at 1280 × 960 with a fixed exposure of 20,006 µs and 4× gain. Both fits used the middle row (480) and its center 96 pixels.

| Capture | Exposure midpoint to DMA completion | Observed fit interval |
|---|---:|---:|
| `pass-2` | 20,318 µs | 18,259–22,377 µs |
| `pass-3` | 20,076 µs | 19,116–21,035 µs |

The two estimates differ by 242 µs. A subsequent live recording applied the 20,076 µs fit to all 60 frame timestamps with zero frame ID gaps. These measurements use the camera's clock. Pairing frames with robot joint positions requires a measured clock alignment.

## RGB capture comparison on 2026-12-10

Each camera streamed color to the same PC for 60 seconds after warmup. The PoE stream used the board's H.264 recording mode and a single-threaded PyAV decoder. The OAK-D Lite used DepthAI over USB 3. The RealSense D405 used its color stream over USB 3.2. The PC timestamps mark when a decoded color image was ready.

| Camera | Frame size | Decoded fps | Intervals over 50 ms | Longest PC interval |
|---|---|---:|---:|---:|
| ESP32-P4 PoE / OV5647 | 1280 × 960 | 30.008 | 9 | 97.195 ms |
| Luxonis OAK-D Lite | 1280 × 720 | 29.951 | 0 | 36.647 ms |
| RealSense D405 | 1280 × 720 | 29.997 | 1 | 63.882 ms |

All three runs had consecutive sequence numbers at the receiver. The D405 supplied its SDK sequence counter. PoE capture intervals stayed between 33.318 and 33.328 ms, including around the longest PC interval, when two frames arrived within 4 ms of their predecessors. The recorded frame sequence contained every capture in that run.

The shared LED run logged 100 switches while all three streams were active. The images had insufficient contrast to resolve the switches across all three views. A later ceiling-light test measured the relative response of the cameras.

## Ethernet delivery timing on 2026-12-10

A PoE timing trace separated the sensor and encoder clocks, completion of each HTTP chunk at the PC, and completion of BGR decoding. In the baseline trace the encoder finished frames at approximately 33.32 ms intervals. The longest interval between complete chunks at the PC was 65.68 ms. Decoding and color conversion took 1.80 ms at the median and 2.23 ms at p95. The application video payload averaged 0.91 Mbit/s on the 100 Mbit/s link.

The Ethernet HTTP servers enable `TCP_NODELAY` to send the small writes that make up an HTTP reply or video chunk promptly. The camera ping took 1–2 ms. A fresh `/clock` request completed in 55.1 ms before the change and 3.7 ms afterward on the same PC. The fastest persistent `/clock` round trip after the change was 1.37 ms.

| PoE run | Mode | Frames | Gaps over 50 ms | Longest PC gap |
|---|---|---:|---:|---:|
| Before | 1280 × 960 at 30 fps | 1801 | 4 | 65.8 ms |
| After | 1280 × 960 at 30 fps | 1801 | 2 | 54.5 ms |
| After repeat | 1280 × 960 at 30 fps | 1801 | 1 | 62.9 ms |
| After, tracing chunk parts | 1280 × 960 at 30 fps | 1801 | 0 | 47.4 ms |

All runs delivered all frame IDs at 30.008 fps. In the repeat run, the center-row calibration and clock samples around the recording estimated exposure-to-decoded-PC delay at 42.6 ms median and 44.3 ms p95.

## RTP over UDP bench on 2026-12-10

The revision 3.2 board ran the same 1280 × 960 H.264 recording mode at 20,006 µs exposure throughout. The PC decoded color with one PyAV thread. The four 60-second runs followed TCP, UDP, UDP, TCP order with 60 warmup frames per run. All four delivered 1,801 consecutive frame IDs at 30.008 fps. Both UDP sessions had zero RTP sequence gaps, late packets or malformed packets.

| Transport | Gaps over 50 ms | Longest decoded-frame gap | Estimated exposure-to-image median | Estimated exposure-to-image p95 |
|---|---:|---:|---:|---:|
| TCP | 2 | 77.1 ms | 42.9 ms | 44.5 ms |
| RTP/UDP | 3 | 52.9 ms | 42.6 ms | 43.4 ms |
| RTP/UDP repeat | 1 | 50.5 ms | 42.7 ms | 43.3 ms |
| TCP repeat | 4 | 72.9 ms | 42.6 ms | 44.3 ms |

The exposure estimates use the saved center-row LED calibration and the fastest `/clock` samples bracketing each run. The median time from DMA completion to encode completion was 19.8 ms in each run, and the complete encoded frame reached PC code about 1 ms after encode completion on either transport. Video payload averaged about 0.89 Mbit/s on this scene.

In a separate live test the PC discarded one packet from a predictive picture. The receiver detected one RTP sequence gap, discarded the incomplete picture and two dependent pictures, and decoded again at the next keyframe after a 134.2 ms gap. The short UDP recording test also saved all 120 frames with calibrated exposure times.

## RGB delivery and shared-light response on 2026-12-10

Each camera streamed color alone for 60 seconds after warmup. The PoE camera used H.264 over TCP at 1280 × 960 with 20,006 µs exposure. Both USB cameras used 1280 × 720 color. The timestamps measure when BGR pixels were ready for the PC application. All three delivered consecutive frame IDs in their isolated runs. The D405 used its SDK sequence counter.

| Camera | Decoded fps | Gaps over 50 ms | Longest gap |
|---|---:|---:|---:|
| PoE OV5647 | 30.007 | 0 | 49.8 ms |
| OAK-D Lite | 29.951 | 0 | 36.4 ms |
| RealSense D405 | 29.998 | 1 | 50.6 ms |

With all three streaming, the operator switched the ceiling lamp visible to all lenses. Each camera detected the same 15 changes. The median time to the first changed image was 17.5 ms earlier for OAK-D Lite and 30.9 ms later for D405, relative to PoE. OAK-D Lite showed the change before PoE on 14 of 15 switches. D405 showed it after PoE on all 15. The paired measurements use the same PC clock and the light response at the lamp's position in each image.

During the 60.05 seconds common to all three streams, the PoE, OAK-D Lite and D405 had 3, 5 and 1 intervals over 50 ms, respectively. Their longest intervals were 63.7, 106.1 and 51.0 ms. Their frame sequence numbers remained consecutive. The test scene was a ceiling light. Workpiece sharpness under motion and image alignment with robot poses still need a workspace run.

## Source preview checks on 2026-12-11

Both stock ESP32-P4 profiles built from a fresh source copy on Windows using the checked-in defaults, ESP-IDF v5.5.3 and cached copies of the locked components. Both had the 1280 × 960 recording mode enabled. `tools/verify_build.py` confirmed the silicon ranges and the linked capture timestamp hook. The live hardware measurements above used revision 3.2.

Three native runs and 24 Python tests passed on the fresh copy. The native tests exercised JPEG and H.264 frame ownership, C-to-Python RTP packet fixtures and the mock USB adapter. The Python suite covered recording, loss recovery, LED timing, metadata and audio.

## Preview support

| Path | Bench coverage | Qualification remaining |
|---|---|---|
| PoE MJPEG | 1920 × 1080 JPEG snapshots and browser preview. Delivery rate varied with the image size | Enclosed operation and longer power and thermal tests |
| PoE H.264 | 1280 × 960 at 30 fps over TCP and RTP/UDP. The firmware also has a 1920 × 1080 mode | Longer recordings with workspace motion |
| Audio | One-channel mic WAV and speaker playback through the onboard codec | Concurrent audio and video and their relative timing |
| USB webcam | Compiled bulk MJPEG UVC mode advertising 1920 × 1080 at 30 fps | Power rework, host-VBUS sensing, enumeration and sustained transfer |
| Frame timing | Frame IDs and device timestamps in JPEG and H.264, plus center-row LED calibration in recording mode | Camera-to-robot clock alignment in the installed workcell |

## Open work

Camera integration remains open in [bench.md](bench.md). It covers CSI/module compatibility, startup with the camera firmware, actual pixel format and image quality, sustained rate, dropped frames, PoE/USB current and power selection, webcam enumeration and suspend, thermal stability, and exposure/host/robot timing calibration.

Qualify long-run recording under workspace motion and measure exposure-to-host timing and alignment with robot state. The stop/observe/pick workflow remains useful for qualifying still images.
