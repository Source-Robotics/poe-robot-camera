# Board test before fitting the camera

This separate ESP-IDF project runs on an ESP32-P4 revision 3.x. It checks PSRAM, the hardware JPEG encoder and the Waveshare board's IP101 Ethernet interface. It draws its own 1920 × 1080 color chart. USB-C supplies power, the programming connection and a 115200 baud UART log.

The diagnostic loads into RAM. A reset returns the board to its installed firmware. Two settings apply specifically to the IDF 5.5.3 RAM app. The SDK's unsplit memory layout keeps PSRAM writable when the app is linked into internal RAM. The linker reserves the startup table at the end of internal RAM data before the heap can use that space. The read/write pattern and the SDK startup memory test both run in the diagnostic.

From the camera project root, build with the installed ESP-IDF 5.5.3 toolchain:

```powershell
.\tools\build.ps1 -ProjectDirectory .\bench\board
```

From the same directory in an active ESP-IDF terminal, substitute the board's COM port. Check that the reported chip revision is 3.x before loading the test:

```powershell
python -m esptool --chip esp32p4 -p COM6 --no-stub flash_id
python -m esptool --chip esp32p4 -p COM6 -b 115200 --no-stub load_ram bench/board/build/robotcam_board_check.bin
python -m serial.tools.miniterm --dtr 0 --rts 0 COM6 115200
```

The app prints the PSRAM capacity, the read/write result for one frame buffer, the size of the JPEG and the encode time for that chart. The periodic uptime line confirms it is still running. A single chart does not characterize streaming speed or camera timing.

With Ethernet connected to a network that provides DHCP, the UART reports the negotiated link speed and IP address. Open `/health` on that address and fetch `/test.jpg`. The first route reports the test status. The second returns the generated color chart for a host-side decode check.

To check PoE, start the diagnostic while on a PoE switch or injector, verify the HTTP response, then disconnect USB-C and verify the same RAM session remains reachable and its uptime advances. A reboot or loss of the RAM diagnostic needs a separate cold power test. Waveshare documents simultaneous USB-C and PoE power for this board. [Waveshare FAQ](https://docs.waveshare.com/ESP32-P4-WIFI6-POE-ETH/FAQ)

The camera module and ribbon are needed for sensor detection, CSI capture, image quality and exposure timing. The board test uses the USB-C serial port. A USB-A webcam test requires the [device power conversion](../../docs/hardware.md#required-usb-conversion).

The onboard microphone can be tested on the bare board. Send `mic on` at the USB-C serial console and follow the [WAV recording instructions](../../docs/audio.md#record-the-onboard-microphone). Send `mic off` afterward.

With the speaker connected, send `speaker on` and follow the [tone and WAV playback instructions](../../docs/audio.md#play-through-the-speaker). Send `speaker off` afterward.

## Board tested on 2026-12-05

| Check | Observed result |
|---|---|
| USB-C and boot ROM | Windows enumerated COM6. The ROM responded and identified ESP32-P4 revision 3.2 and 32 MB of SPI flash. A normal reset loaded the installed flash bootloader. |
| PSRAM | 32 MiB at 200 MHz. Both the SDK startup memory test and a write/read pattern across a 4,147,200-byte image buffer passed. |
| Hardware JPEG | Encoded one synthetic 1920 × 1080 chart in 20,454 µs. Output size was 35,594 bytes. The PC decoded all eight expected color bands. |
| Wired Ethernet | Negotiated 100 Mbit/s, received a DHCP address and served both HTTP routes to the PC. |
| PoE with USB-C removed | COM6 disappeared. The same RAM session answered three health requests over eight seconds and returned the same JPEG bytes. The observed uptime advanced from 97.6 s to 105.7 s. |

The diagnostic ran from RAM throughout. The original bootloader and firmware are still installed. This check covers a PoE power handoff and a single synthetic frame. Cold boot on PoE, power draw, continuous encoding and live capture remain for the camera bench. Revision 3.2 matches the `p4-rev3` camera firmware build.

## Onboard microphone tested on 2026-12-05

The RAM diagnostic captured a non-silent one-second clip over Ethernet on the same revision 3.2 board. The host decoded 16,000 samples in a 32,044-byte WAV. That request took 1.12 seconds, including ADC startup and transfer. The host fetched the board's health response and synthetic JPEG while the clip was still in progress.

Short clips of 100 and 137 ms also decoded with the expected sample counts. The server rejected an invalid duration and returned HTTP 403 while disarmed. Disarming during capture canceled the request, and the next arm and capture worked. The board was left disarmed. The audio checks saved signal statistics only.

Explicitly setting GPIO11 to input mode resolved the initial all-zero reads. Further bench work covers concurrent capture with the CSI sensor and the relationship between audio samples and image exposure.

## Speaker bench check on 2026-12-05

The revision 3.2 board acknowledged 6,400 samples for a 400 ms, 660 Hz tone at 50 percent PCM level from the RAM diagnostic. The request completed in 0.59 seconds, including upload, startup and playback drain. The PC fetched the board's health response and synthetic JPEG while playback was in progress.

The operator heard the 1.2-second, 740 Hz follow-up tone at 100 percent PCM level through the connected speaker. The DAC was set to −18 dB for both tests.

The service rejected requests while disarmed and validated the WAV header, length and media type. Disarming interrupted a silent test clip. Re-arming let the board play another clip. Both audio controls finished disarmed.

## Vocal playback on PoE on 2026-12-05

A 4.8-second excerpt of *Cat Duet*, sung by Ada Jones and Billy Murray, was converted from MP3 to 16 kHz mono PCM WAV and played at 100 percent PCM level with the DAC set to −18 dB. The operator confirmed hearing the vocals through the connected speaker. [Library of Congress recording](https://www.loc.gov/item/jukebox-126317/)

The speaker was armed over USB-C before the cable was removed. Windows confirmed that COM6 disappeared. The same RAM session remained reachable and acknowledged all 76,800 samples with only PoE Ethernet connected. The speaker stayed armed for replay and the mic stayed disarmed.
