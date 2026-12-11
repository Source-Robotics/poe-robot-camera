# SourceCam PoE bill of materials

Quantities are for one camera in the tested stock PoE configuration. The bench used ESP32-P4 revision 3.2. Read the actual chip revision before choosing the firmware build. [Build instructions](firmware.md#install-and-build)

## Camera and bench setup

| Qty | Part | Specification |
|---:|---|---|
| 1 | Controller | Waveshare **ESP32-P4-WIFI6-POE-ETH**, basic kit SKU 32832. Check that the PoE hardware is fitted. [Waveshare board](https://docs.waveshare.com/ESP32-P4-WIFI6-POE-ETH) |
| 1 | Camera module | Innomaker **CAM-OV5647 with the M12 FOV90 lens**. The module has a 39 × 39 mm PCB and four Ø2.2 mm mounting holes. [Innomaker module](https://www.inno-maker.com/product/cam-ov5647/) |
| 1 | Camera ribbon | 15-way, 1.0 mm pitch Raspberry Pi 4-style CSI ribbon that mates with the actual contacts at both ends and preserves the pin mapping. Choose a length that reaches without tension. [Ribbon checks](assembly.md#connect-the-camera-ribbon) |
| 1 | Ethernet cable | RJ45 patch cable from the camera to the powered PoE port. Allow space for the plug boot, latch and bend. |
| 1 | PoE source | PoE switch or injector compatible with the Waveshare board. With an injector, connect its data input to the recording PC's LAN. |
| 1 | Programming cable | USB-C data cable from the PC to the Waveshare USB-C port for firmware and the 115200 baud serial console. [USB-C port](https://docs.waveshare.com/ESP32-P4-WIFI6-POE-ETH#hardware-description) |

The recording PC can share the camera's existing LAN. The camera gets an address from DHCP. [First image over PoE](recording.md#first-image-over-poe)

## Mounting hardware

| Qty | Part | Specification |
|---:|---|---|
| 4 | Controller standoffs and screws | PCB outline 55 × 68 mm, hole centers 48 × 33 mm apart. Measure the holes, offsets and component heights on your board before choosing fasteners and standoff length. [Waveshare dimensions](https://docs.waveshare.com/ESP32-P4-WIFI6-POE-ETH#dimensions) |
| 4 | Camera standoffs and screws | Size for the module's Ø2.2 mm holes. Measure their spacing on your module and choose the standoff length after setting focus. [Innomaker specifications](https://www.inno-maker.com/product/cam-ov5647/) |
| 1 | Housing and overhead mount | Set the lens opening, mounting dimensions and fasteners from the first fit check. The enclosure design is in progress. [Mounting checks](assembly.md#fit-the-housing) |

## Optional parts

| Qty | Part | Specification |
|---:|---|---|
| 1 | Speaker | 8 Ω, 2 W speaker with a matching MX1.25 two-pin plug for `SPK`. Waveshare lists a speaker in the basic kit. The microphone is on the controller. [Waveshare kit contents](https://www.waveshare.com/esp32-p4-wifi6-poe-eth.htm) |
| 1 set | Exposure calibration parts | Red LED, 330 Ω series resistor and two jumper leads. Use the GPIO20 wiring in the calibration procedure. [LED calibration](bench.md#calibrate-exposure-timing-with-an-led) |
