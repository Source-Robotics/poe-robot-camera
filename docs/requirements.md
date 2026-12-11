# Camera prototype requirements

Agreed 2026-11-27: a fixed camera looking at a robot workspace, using the Waveshare ESP32-P4-WIFI6-POE-ETH and Innomaker OV5647 M12 FOV90 module.

- PoE supplies power and Ethernet video through one cable.
- USB-A is the webcam data port. A qualified hardware rework must make it a USB device power input before a single USB cable supplies power and video.
- USB uses UVC MJPEG. Ethernet supports MJPEG with fresh JPEG snapshots, and an optional H.264 elementary stream for bandwidth-efficient viewing.
- One capture/encoder pipeline runs at a time. Mode selection is persistent through the programming UART; optional host-VBUS sensing selects USB automatically at boot. Changing modes reboots; live seamless handover is not required.
- Start with the driver's OV5647 1920x1080 RAW10 30 fps sensor mode. Pixel formats and actual dimensions are verified at startup. No unsupported frame-rate or resolution negotiation is silently accepted.
- Capture uses DMA buffers and hardware encoding. Encoded buffers are bounded and have explicit ownership. Slow clients cannot accumulate an unbounded history.
- Every delivered JPEG and H.264 frame contains its own frame ID, boot ID, DMA-completion timestamp, dequeue timestamp and encode-completion timestamp. Timestamp units are microseconds since boot.
- DMA-completion is explicitly distinguished from exposure time. Clock synchronization and exposure-time calibration are not claimed until measured. Network/USB host tools preserve raw frame metadata.
- Snapshot requests select a future frame after a configurable guard interval. The guard is not a hardware exposure trigger and requires calibration against the maximum exposure/readout time.
- Manual exposure/gain settings are applied through OV5647 register controls before streaming. Automatic modes report exposure as unknown; requested manual values are marked as settings, not per-frame measured telemetry.
- No robot motion is commanded by this project. Calibration and perception run on the host.

Acceptance before hardware: build an ESP32-P4 image, test metadata codecs against corrupt inputs and split transport reads, test buffer lifetime/backpressure and fresh-frame selection, and document power wiring and bench qualification. Acceptance on hardware: confirm sensor ID and CSI pinout, both power modes, USB enumeration, frame metadata continuity, actual capture cadence, slow/disconnected receiver behavior, and measured timestamp/latency distributions. Hardware is not connected for this work session.
