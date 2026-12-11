# Pinned upstream components

The application builds with ESP-IDF **v5.5.3**, commit `2c211b236707889e8400c4dc5644dd5c4ee071e0`, target ESP32-P4; RISC-V GCC `esp-14.2.0_20251107`. The SDK and toolchain are downloaded build inputs, not tracked project files. `dependencies.lock` pins registry packages and their content hashes. Retain it when rebuilding.

## esp_video

Copied from [espressif/esp-video-components](https://github.com/espressif/esp-video-components/tree/4b6cf9ab50f9158596cb4faf9572229fed1c27c4/esp_video), commit `4b6cf9ab50f9158596cb4faf9572229fed1c27c4`, component version 2.6.0. The vendored build inputs include Espressif's MIT license and original file notices. The V4L2 headers retain their own SPDX expressions and BSD terms. [esp_video license](esp_video/LICENSE) · [V4L2 header notice](esp_video/include/linux/videodev2.h)

Local changes:

- `src/device/esp_video_device_common.c`: define a weak `robotcam_on_capture_done(buffer, length)` hook and call it in the controller's completion ISR immediately before `CAPTURE_VIDEO_DONE_BUF`, excluding skipped/backup buffers. The strong application hook records monotonic time and frame ID by buffer pointer. It allocates nothing and never blocks or logs. This records DMA completion; it adds no exposure or clock-synchronization guarantee.
- `idf_component.yml`: remove source-tree sibling `override_path` entries, so sensor/IPA/SCCB dependencies resolve from the registry and are pinned by the project lock file.
- `CMakeLists.txt`: restrict `esp_hal_cam` to IDF >=6.1 on ESP32-P4, matching the APIs guarded for that SDK. IDF 5.5.3 does not contain that component. Other upstream source is unchanged.

## usb_device_uvc

Copied from registry package **espressif/usb_device_uvc 1.2.0~1**, upstream [esp-iot-solution](https://github.com/espressif/esp-iot-solution/tree/12f6ca1182ec48889b17ec570fadaaf267cb336e/components/usb/usb_device_uvc), commit `12f6ca1182ec48889b17ec570fadaaf267cb336e`. License: [Apache-2.0](usb_device_uvc/license.txt), with original notices retained. Registry integrity metadata and examples/tests not needed for the build were omitted. Project Git records the patched source.

Local changes:

- `usb_device_uvc.c`: when `ROBOTCAM_USB_VBUS_GPIO >= 0`, pass the SDK's `USB_PHY_SELF_POWERED_DEVICE` OTG I/O mapping into `usb_new_phy`. A conditioned **host-side** VBUS signal drives B-valid; PoE board power is not substituted for host presence.
- `tusb/usb_descriptors.c`: advertise self-power capability with `TUSB_DESC_CONFIG_ATT_SELF_POWERED`; the upstream 500 mA maximum remains. Electrical qualification and USB suspend-current compliance are not implemented by this descriptor.
- `usb_device_uvc.c`: reject frame index zero before indexing the frame table, require the advertised frame interval, propagate PHY initialization failure, and avoid waiting forever for a completion notification if a USB frame transfer was rejected. Only the single enabled camera path is changed.

The upstream driver copies an application frame into its dedicated transfer buffer, then immediately invokes the return callback. The application holds its reference until that callback. Capture gates against mounted/suspended/streaming stack state and consumes a bounded request from the frame callback, so a stalled bulk reader does not keep encoding and a resume without a new commit can run again. Only the video task updates its last-frame ID. The capture timestamp remains in JPEG APP15; upstream UVC payloads do not carry our 64-byte record as a separate extension unit.

## Resolved dependencies

The build lock includes `esp_cam_sensor 2.7.0`, `esp_ipa 2.5.0`, `esp_sccb_intf 1.0.0`, `esp_h264 1.4.1`, `tinyusb 0.21.0~6`, `usb_host_uvc 2.6.0`, and `cmake_utilities 0.5.3`. Optional dependency resolution can include packages whose feature is disabled; consult the lock for exact entries rather than assuming they are linked. Registry packages keep their own licenses in `managed_components/` after resolution. Do not replace or remove their notices when distributing a binary/source package.

Source Robotics application and host code are distributed under the [MIT license](../LICENSE). Each vendored component retains the license listed above.
