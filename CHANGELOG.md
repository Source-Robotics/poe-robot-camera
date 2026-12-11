# Changelog

## Unreleased

## [0.1.0] - 2026-12-11

### Added

- Record H.264 over TCP or RTP/UDP in either Ethernet H.264 mode. UDP recordings include packet loss and keyframe recovery counts.
- Fit exposure timing from a GPIO20 LED and apply a saved calibration when indexing recorded frames.
- Document the tested hardware, revision-specific build commands and setup for the GitHub preview.
- Add a bill of materials and an assembly and connection guide for the stock PoE setup.

### Changed

- License the Source Robotics code and documentation under MIT. Upstream components retain their licenses.
- Name the project SourceCam PoE.
- Shorten the README and put build, recording and audio details in task guides.

### Fixed

- Send small HTTP writes promptly on TCP to reduce delayed frames at the receiver.

## 30 fps recording mode — 2026-12-09

- Added a 1280 × 960 H.264 recording mode that sets the OV5647 sensor cadence to 30 fps. The recorder saves compressed video and camera and host times for every frame.
- Recorded and decoded 3,600 consecutive frames at 30.01 fps on the revision 3.2 bench board.

## Workspace exposure and preview — 2026-12-09

- Measured and tuned the OV5647 preview with fixed and automatic exposure. New builds use 20 ms and 4× gain with hardware demosaic and display gamma.
- Read exposure line and frame lengths from the sensor to use the timing of the programmed mode. Automatic exposure reports unknown per-frame exposure and gain and keeps the programmed frame length.
- Measured detailed-scene delivery at 10.49 fps in MJPEG and 26.78 fps in a short hardware H.264 trial. A guarded 1080p JPEG took 269 ms at p95 from request to decoded image.
- Verified live 1080p MJPEG video continued on PoE after USB-C was unplugged.

## First live OV5647 bench run — 2026-12-09

- Backed up the board's original flash and booted the revision 3.2 camera application. Verified 1080p JPEG capture, sensor color bars and Ethernet delivery on the connected OV5647.
- Recorded the dark live scene and the lower Ethernet delivery rate on the larger color-bar frames. Restored the regular camera application after diagnosis. A well-lit workspace remains to be checked.

## Speaker playback prototype — 2026-12-05

- Added independent speaker control and on-demand playback of WAV clips and generated tones over Ethernet. The amplifier runs during a clip and powers down afterward.
- Verified audible playback, clip validation, cancellation and concurrent JPEG access on the revision 3.2 RAM diagnostic.

## Onboard microphone prototype — 2026-12-05

- Added on-demand mono WAV clips over Ethernet using the Waveshare board's ES8311 codec. The board starts disarmed and accepts mic commands through the programming UART.
- Verified a one-second clip, repeated short clips, cancellation and concurrent JPEG access on the revision 3.2 RAM diagnostic. Added host decoding and WAV format tests.

## Host capture prototype — 2026-12-05

- Added one frame input for ordinary webcams, recordings, network video and JPEG snapshots. Device metadata is optional. The host records receive time on its own performance counter.
- Verified recorded video, a standard MJPEG test stream and the live PoE board chart. Four host input tests cover original JPEG bytes, optional timing records, malformed records and recorded frames.

## Initial prototype — 2026-11-27

- Prepared native ESP-IDF firmware for OV5647 capture, hardware JPEG/H.264, PoE Ethernet and gated USB UVC MJPEG modes.
- Added per-frame metadata, bounded reference-counted buffers, fresh-frame snapshots, a host receiver and native protocol/ownership tests.
- Documented the required USB power conversion, uncalibrated timing semantics and bench acceptance work. No board was connected or flashed; no public release was created.
