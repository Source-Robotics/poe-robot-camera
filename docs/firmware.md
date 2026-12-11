# Build and flash SourceCam PoE

Assemble the stock PoE hardware before the first flash. The Waveshare USB-C port is the programming and serial connection. For a bare controller, the RAM diagnostic can check PSRAM, Ethernet and audio before you fit the sensor. [Assembly guide](assembly.md) · [Board diagnostic](../bench/board/README.md)

## Install and build

Install **ESP-IDF v5.5.3** with ESP32-P4 support, then open its activated terminal in the repository root. Read your chip revision through USB-C. Replace `COM7` with the serial port that appeared on your PC. [ESP-IDF setup](https://docs.espressif.com/projects/esp-idf/en/v5.5.3/esp32p4/get-started/)

```powershell
python -m esptool --chip esp32p4 --port COM7 chip_id
```

For **ESP32-P4 revision 3.x**, including the tested revision 3.2 board, use the revision 3 profile.

```powershell
idf.py -B build-rev3 -D SDKCONFIG=sdkconfig.rev3 -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;configs/p4-rev3.defaults" -p COM7 flash monitor
```

For **revision 0.x/1.x**, use the default profile. This profile has been compile checked. The camera bench tests used revision 3.2.

```powershell
idf.py -p COM7 flash monitor
```

Use the same build directory and settings for later flashes. Select the profile matching the chip revision so the SDK's flash check passes. The dependency lock pins the ESP-IDF registry components. [Upstream versions and licenses](../vendor/README.md) · [Dependency lock](../dependencies.lock)

## Serial console and boot mode

After boot, look for OV5647 detection and the DHCP address in the log. On a fresh stock configuration the camera starts in Ethernet MJPEG mode. Send `mode auto` to restore automatic selection if a previous mode was saved in NVS. Mode changes save to NVS and reboot the camera. Send each command with a newline. Ctrl+] exits the ESP-IDF monitor. [Serial commands](protocol.md#programming-uart) · [First image over PoE](recording.md#first-image-over-poe)

## Image settings

Use ESP-IDF `menuconfig` under **Robot camera** to change exposure, analogue gain and the ISP tone curve. Fresh builds default to approximately 20 ms exposure and 4× gain with hardware demosaic and display gamma. Set exposure to zero to use automatic exposure and gain at a fixed frame length. On rebuild, an existing `sdkconfig` supplies its saved settings. [Exposure calibration](bench.md#calibrate-exposure-timing-with-an-led)

## Test and package

On Windows, the build wrapper can run the same revision 3 profile with the installed SDK.

```powershell
.\tools\build.ps1 -BuildDirectory build-rev3 -IdfArguments @(
  '-D','SDKCONFIG=sdkconfig.rev3',
  '-D','SDKCONFIG_DEFAULTS=sdkconfig.defaults;configs/p4-rev3.defaults',
  'build')
```

```powershell
python tools/verify_build.py build-rev3
python -m unittest discover -s tests -v
```

`verify_build.py` checks the resolved firmware settings and linked capture hook. On Windows, `tools/test.ps1` also runs native tests with MSVC C Build Tools. Pass `-Python <python.exe>` to select a Python 3.10+ interpreter. With a clean source commit, `python tools/package.py build-rev3` makes a local bench ZIP with flash files, configuration, source commit and checksums. [Validation](validation.md) · [Source layout](files.md)

## USB compile check

The USB compile profile exercises VBUS sensing with an example GPIO. Use this profile for compilation only. For a modified board, qualify the power circuit, select the actual VBUS pin under **Robot camera** and enable the rework setting. [USB hardware](hardware.md#required-usb-conversion)

```powershell
.\tools\build.ps1 -BuildDirectory build-usb-check -IdfArguments @(
  '-D','SDKCONFIG=sdkconfig.usb-check',
  '-D','SDKCONFIG_DEFAULTS=sdkconfig.defaults;configs/usb-compile-check.defaults',
  'build')
```
