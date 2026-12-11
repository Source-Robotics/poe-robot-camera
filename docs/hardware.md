# Hardware and power

The PoE bench used a Waveshare ESP32-P4-WIFI6-POE-ETH with ESP32-P4 revision 3.2 and an Innomaker CAM-OV5647, M12 FOV90. Use the stock PoE setup for the first build. [Bill of materials](bom.md) · [Assembly and connections](assembly.md) · [Live verification](validation.md#live-ov5647-bring-up-on-2026-12-09)

## Ports and power paths

The [Waveshare product page](https://www.waveshare.com/esp32-p4-wifi6-poe-eth.htm) and [wiki](https://www.waveshare.com/wiki/ESP32-P4-WIFI6-POE-ETH) identify PoE, camera and USB interfaces. The manufacturer's schematic shows:

- The stacked connector's USB-C data pair goes to CH343P, a USB-to-UART bridge. Use this port for flashing, logs and power as supported by the board.
- The USB-A data pair goes to the ESP32-P4 USB OTG interface. Firmware can operate that controller as a UVC device.
- USB-A VBUS is `VBUS_OUT`, driven from board `VCC_5V` through U2, **DIO7003HEST5**. R2 pulls its enable high. Its source path is not controlled by an ESP32 GPIO.
- C1 and C2 are each 100 µF around the 5 V source circuit. A conversion to a USB power input must account for actual host-visible capacitance and inrush.

Consequently the stock USB-A socket cannot be treated as an ordinary USB device power inlet merely by changing firmware. Avoid directly connecting its powered VBUS to a computer's powered VBUS. A cable that only omits VBUS also does not provide the user's requested one-cable power and data, or the required host-presence signal.

## Required USB conversion

A qualified adapter/rework must provide all of the following:

1. Preserve USB high-speed D+, D−, ground, differential routing and shielding through a suitable device connection. Choose a device connector/adapter deliberately; do not rely on an arbitrary A-to-A cable.
2. Isolate the board's existing USB-A source output from the host's VBUS. Review U2 and all other supply paths on the actual board revision.
3. Feed host VBUS into a protected board supply path capable of powering the camera. Provide reverse-current blocking and power selection/ORing so PoE, the programming supply and USB cannot back-feed each other. Size the current limit, inrush control and protection from measured load and the selected host's negotiated current budget.
4. Sense **host-side VBUS**, even when PoE independently powers the board. Condition it to a valid ESP32 GPIO input level; do not apply 5 V directly. Ensure a defined low state without a host, and avoid powering the GPIO through the sense circuit while the MCU is unpowered.
5. Route that conditioned signal to a verified free GPIO. `ROBOTCAM_USB_VBUS_GPIO` connects it to the USB PHY's B-valid signal; it also selects the mode at boot. GPIO2 in the compile-check file is an example, not an assigned net.
6. Measure startup/streaming current, current before enumeration, and suspend behavior. The descriptor advertises self-power capability and up to 500 mA USB demand. This is not evidence that the board meets a USB 2.0 host's power budget. The current prototype keeps sensor capture running when the viewer stops; it does not implement a USB-compliant low-power suspend state.

Enable `ROBOTCAM_USB_POWER_REWORKED` only after that circuit is qualified. This option is an acknowledgment of physical wiring; it cannot turn off U2. A PoE-powered USB data test still requires isolated host VBUS and correct sensing. Simultaneous supplies need power-path qualification before being plugged in together.

For an eventual enclosure/PCB, a device-facing USB-C connector with proper CC termination, protection and a designed power path is easier to make unambiguous than exposing a repurposed host-style Type-A socket. That is a future hardware decision; this firmware uses the P4 controller already connected to USB-A.

## Camera and board signals

Check the actual CSI connector pin count, pitch, contact orientation, lane mapping, grounds, I²C and supply against both manufacturers before applying power. A fitting ribbon is not sufficient evidence of a matching pinout. OV5647 must use the module's 24 MHz clock; the driver mode is `MIPI_2lane_24Minput_RAW10_1920x1080_30fps`.

| Function | Firmware configuration |
|---|---|
| CSI sensor SCCB/I²C | SDA GPIO7, SCL GPIO8, 100 kHz |
| Sensor reset / PWDN | No separate GPIO assigned; module and adapter must provide correct levels |
| Ethernet PHY | IP101, address autodetect, reset GPIO51 |
| RMII | MDC31, MDIO52, TX_EN49, TXD0/1 34/35, CRS_DV28, RXD0/1 29/30, REF_CLK50 |
| Programming UART | P4 UART0 via CH343P, default GPIO37/38, 115200 baud |
| C6 reset | GPIO54 held low; Wi-Fi/Bluetooth unused |
| Microphone codec | ES8311, I²C address 0x18 on the sensor's bus |
| Codec I²S | MCLK GPIO13, BCLK GPIO12, LRCK GPIO10, mic data GPIO11, speaker data GPIO9 |
| Audio amplifier enable | GPIO53 active high for playback through the speaker socket |
| USB host VBUS sense | Disabled by default (`-1`); actual conditioned GPIO chosen after rework |

The build uses a conservative 16 MB flash layout, within the board's advertised 32 MB flash. ESP-IDF requires separate silicon profiles for P4 revisions 0.x/1.x and 3.x. The default is 0.x/1.x; `configs/p4-rev3.defaults` selects 3.0 and later 3.x. Read the actual revision with esptool through USB-C before choosing a binary; the product name alone does not identify it.

Three raw RGB565 buffers use about 12.4 MB, or about 9.3 MB for YUV420 H.264 input; three encoded slots use 6 MiB, plus codec/driver memory. USB adds a 2 MiB transfer buffer. Verify PSRAM allocation, headroom and long-run stability in both modes.

## Mounting references

- The Waveshare PCB is 55 × 68 mm with 48 × 33 mm mounting-hole spacing. Measure hole offsets from the board edges, component heights and connector clearances on the actual board. [Waveshare dimensions](https://docs.waveshare.com/ESP32-P4-WIFI6-POE-ETH#dimensions)
- The Innomaker module has a 39 × 39 mm board and four Ø2.2 mm holes. Measure its hole spacing and the lens protrusion at the intended focus. [Innomaker specifications](https://www.inno-maker.com/product/cam-ov5647/)
- On an enclosure prototype, check that the front opening leaves the frame corners clear. Fit the RJ45 plug and latch, retain USB-C programming access and allow the CSI ribbon to bend gently. Run a longer 30 fps recording with the lid on to assess temperature and frame delivery.

## Manufacturer references

- [Waveshare product](https://www.waveshare.com/esp32-p4-wifi6-poe-eth.htm) and [schematics/downloads wiki](https://www.waveshare.com/wiki/ESP32-P4-WIFI6-POE-ETH).
- [Waveshare ESP32-P4 codec pin definitions](https://github.com/waveshareteam/Waveshare-ESP32-components/blob/master/bsp/esp32_p4_platform/include/bsp/esp32_p4_platform.h) and [Espressif ES8311 driver](https://components.espressif.com/components/espressif/esp_codec_dev/versions/1.6.2/readme).
- [Innomaker camera repository](https://github.com/INNO-MAKER/CAM-OV5647): module documentation and mechanical references. Confirm the purchased FOV90 variant.
- [Espressif video components](https://github.com/espressif/esp-video-components) and [UVC device component](https://docs.espressif.com/projects/esp-iot-solution/en/latest/usb/usb_device/usb_device_uvc.html).
