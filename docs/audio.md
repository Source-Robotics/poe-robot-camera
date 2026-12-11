# Microphone and speaker

SourceCam PoE can capture short WAV clips from the onboard microphone and play them through an attached speaker. The two controls start disarmed and use the same codec, one request at a time. Arm them independently from the USB-C serial console at **115200 baud**. [Audio endpoints](protocol.md#audio-over-ethernet) · [Speaker connection](assembly.md#bring-up-power-and-video)

## Record the onboard microphone

In either Ethernet mode or the board diagnostic, send `mic on` at the console. Replace the example address with the camera's address.

```sh
python host/robotcam.py audio http://192.168.1.50 --duration-ms 1000 --output captures/mic-check.wav
```

This saves a 16 kHz, 16-bit mono WAV and prints device timestamps for the read. The clip duration can be 100 to 5000 ms. You can also download the clip from `http://CAMERA_IP:82/audio.wav?duration_ms=1000`. Use `mic off` to disarm it and `http://CAMERA_IP:82/health` to see its state.

## Play through the speaker

Connect the speaker to the board's `SPK` socket with power off. Power the board, then send `speaker on` at the console. Use the Ethernet address to play a test tone or upload a WAV.

```sh
python host/robotcam.py play http://192.168.1.50 --tone-hz 740 --duration-ms 1200 --volume 100
python host/robotcam.py play http://192.168.1.50 --wav captures/mic-check.wav --volume 50
```

Use signed 16-bit mono PCM WAV at 16 kHz and up to five seconds. `--volume` scales the PCM level from 0 to 100 percent and defaults to 50. The amplifier runs during playback and turns off afterward.

For another audio format, convert a short excerpt on the PC with FFmpeg.

```sh
ffmpeg -i song.mp3 -t 5 -ac 1 -ar 16000 -c:a pcm_s16le clip.wav
python host/robotcam.py play http://192.168.1.50 --wav clip.wav --volume 50
```

Arming lasts until reboot or a `speaker off` command. Once armed, a single PoE cable can supply power and carry playback data. [PoE playback bench test](../bench/board/README.md#vocal-playback-on-poe-on-2026-12-05)
