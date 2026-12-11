# SourceCam PoE assembly and connections

This guide covers the Waveshare ESP32-P4-WIFI6-POE-ETH and Innomaker CAM-OV5647 M12 FOV90 combination used in the PoE prototype. Gather the parts and check the exact connector and board revisions before assembly. [Bill of materials](bom.md)

```mermaid
flowchart LR
    lens["Innomaker OV5647"] ---|"15-pin MIPI CSI ribbon"| board["Waveshare ESP32-P4"]
    board ---|"RJ45 power and data"| poe["PoE switch or injector"]
    poe ---|"LAN data"| pc["Recording PC"]
    pc -.->|"USB-C programming and UART"| board
```

## Connect the camera ribbon

1. Disconnect PoE and USB-C before handling the ribbon or lifting either latch. Work on an insulated surface with the lens and boards supported.
2. Locate the connector marked **CAM** on the Waveshare PCB. Its schematic calls it **J3**, a 15-pin Raspberry Pi 4-style CSI port. Both boards use a 15-way camera ribbon for this configuration. [Waveshare schematic, sheet 1](https://files.waveshare.com/wiki/ESP32-P4-WIFI6-POE-ETH/ESP32-P4-WIFI6-POE-ETH-Schematic.pdf#page=1) · [Innomaker connection guide, page 3](https://www.inno-maker.com/wp-content/uploads/2018/08/CAM-OV5647.pdf#page=3)
3. Check contact orientation and cable mapping at both ends. Follow the bare ribbon contacts and the mating contacts in each connector. Check pin 1 against the board reference and confirm ground, 3.3 V, CSI and I²C line-up using the 15-pin Pi connector reference. Backing color and latch shape can vary with cable and connector. [15-pin CSI reference](https://www.raspberrypi.com/documentation/accessories/camera.html#camera-connector-pinout-15-pin)
4. Open each latch gently, insert the ribbon squarely and close the latch. Check that the ribbon is fully seated, the contacts sit inside the connector, and the cable can reach between boards without pulling on the latches.

## Bring up power and video

| Port | Connection |
|---|---|
| Waveshare `RJ45` | Network cable to a powered port on the PoE switch or to the injector's PoE output. The LAN needs DHCP and a route to the recording PC. |
| Waveshare `USB-C` | PC data cable for flashing and the serial console at **115200 baud**. Waveshare allows the programming connection with PoE connected. [Waveshare FAQ](https://docs.waveshare.com/ESP32-P4-WIFI6-POE-ETH/FAQ) |
| Waveshare `USB-A` | Leave empty for the stock PoE build. USB webcam operation requires the documented power rework. [USB power circuit](hardware.md#required-usb-conversion) |
| Optional `SPK` | With power off, connect the speaker's matching two-pin plug. The onboard mic uses the controller's existing codec. [Waveshare connector layout](https://docs.waveshare.com/ESP32-P4-WIFI6-POE-ETH#hardware-description) |

1. Read the ESP32-P4 chip revision and flash the matching build over USB-C. Check the boot log for `OV5647` detection and the DHCP address. [Build and flash](firmware.md#install-and-build)
2. Use `mode ethernet` in the serial console for a first JPEG or browser preview. Open `http://CAMERA_IP/health` and `http://CAMERA_IP:81/stream` using the address from the boot log. Focus the M12 lens on a textured object at the intended working distance. [Snapshot instructions](recording.md#first-image-over-poe)
3. Send `mode record` with a newline and wait for the camera to reboot. The recording profile is 1280 × 960 at 30 fps. Use one recorder at a time. [TCP recorder](recording.md#record-video-for-robot-learning) · [RTP/UDP recorder](recording.md#record-h264-over-udp)
4. With PoE supplying the board, unplug USB-C and check that `/health` still responds and a recording completes over Ethernet. Leave USB-C accessible in the housing for updates and logs.

## Fit the housing

Disconnect PoE and USB-C while fitting the boards or moving the ribbon.

1. Test-fit the controller and camera on their own standoffs. Check screw head clearance, underside components and the full height of the Ethernet jack and USB stack. [Mounting dimensions](hardware.md#mounting-references)
2. Check lens protrusion at the installed focus. Fit the front and inspect all four image corners for clipping. Fit the Ethernet plug and check that its latch releases. Give the CSI ribbon a smooth bend clear of screws and enclosure seams.
3. Attach the housing rigidly to its overhead mount and check that inserting or removing a cable leaves the view in place. If using audio, keep the microphone opening clear and align the speaker with its grille.
4. Run a longer 30 fps recording with the lid on. Check image sharpness on a moving workpiece, temperature and missed frame IDs in `summary.json`. Apply the LED procedure at the recording settings you plan to use if you need exposure timestamps. [Bench checks and calibration](bench.md)

## Setup checks

| Symptom | Check |
|---|---|
| OV5647 detection fails | Remove both power sources and recheck CAM port selection, ribbon seating, contact orientation and pin mapping. |
| USB-C serial port is missing | Try a known data cable and check for the CH343 serial interface in the PC's device list. |
| Camera boots without an Ethernet address | Check the RJ45 link, the switch or injector connections and DHCP. The serial log shows the current address after a lease. |
| Browser preview closes after `mode record` | Use the TCP or RTP/UDP recorder in H.264 mode. Send `mode ethernet` to return to the MJPEG preview. |
| One part of the workspace is soft or dark | Recheck focus on an actual workpiece, aperture clearance at the corners, and lighting before finalizing the lid. |
