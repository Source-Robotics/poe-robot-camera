import io
from email.message import Message
import json
import random
import struct
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
import wave

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'host'))
import robotcam as rc

def metadata(frame=1,boot=1):
    return rc.META.pack(rc.MAGIC,1,15,64,boot,frame,100,110,200,5000,1920,1080)
def jpeg(frame=1):
    return b'\xff\xd8\xff\xef'+struct.pack('>H',66)+metadata(frame)+b'\xff\xd9'


def h264_frame(frame: int, capture_us: int, keyframe: bool = False) -> bytes:
    record = rc.META.pack(rc.MAGIC, 1, 15, 64, 1, frame, capture_us, capture_us + 10,
                          capture_us + 20, 20000, 1280, 960)
    rbsp = bytes((5, len(rc.UUID) + len(record))) + rc.UUID + record + b'\x80'
    escaped = bytearray()
    zeros = 0
    for value in rbsp:
        if zeros >= 2 and value <= 3:
            escaped.append(3)
            zeros = 0
        escaped.append(value)
        zeros = zeros + 1 if value == 0 else 0
    start = b'\x00\x00\x00\x01'
    units = (b'\x67\x80', b'\x68\x80', b'\x65\x80') if keyframe else (b'\x61\x80',)
    return start + b'\x06' + escaped + start + start.join(units)


def http_chunk(payload: bytes) -> bytes:
    return f'{len(payload):x}\r\n'.encode() + payload + b'\r\n'


class ShortReads(io.BytesIO):
    def read(self,n=-1): return super().read(min(n,3) if n>=0 else n)

class AudioReply(io.BytesIO):
    def __init__(self, data, end_us='2100000'):
        super().__init__(data)
        self.headers = Message()
        self.headers['Content-Type'] = 'audio/wav'
        self.headers['X-Boot-Id'] = '0123456789abcdef'
        self.headers['X-Audio-Read-Start-Us'] = '2000000'
        self.headers['X-Audio-Read-End-Us'] = end_us

class ProtocolTests(unittest.TestCase):
    def test_endpoint_ports_and_origin_validation(self):
        self.assertEqual(rc.camera_endpoint('http://camera:80/','/stream',True),'http://camera:81/stream')
        self.assertEqual(rc.camera_endpoint('http://[::1]:8080','/health'),'http://[::1]:8080/health')
        self.assertEqual(rc.camera_endpoint('http://camera:80','/audio.wav',port=82),
                         'http://camera:82/audio.wav')
        for origin in ('https://camera','http://camera/path','http://user:pass@camera','camera','http://camera?x=1'):
            with self.assertRaises(ValueError): rc.camera_endpoint(origin,'/health')
    def test_native_c_vectors_decode_in_python(self):
        p=ROOT/'build-host'
        if not (p/'metadata.bin').exists(): self.skipTest('Run native tests to generate C vectors')
        m=rc.decode_metadata((p/'metadata.bin').read_bytes())
        self.assertEqual(m.boot_id,0x0123456789abcdef); self.assertEqual(m.frame_id,42)
        self.assertEqual(rc.jpeg_metadata((p/'frame.jpg').read_bytes()),m)
        self.assertEqual(rc.h264_sei_metadata((p/'sei.h264').read_bytes()[4:]),m)
    def test_h264_recording_preserves_order_offsets_and_missing_frames(self):
        frames = [h264_frame(7, 100000, keyframe=True), h264_frame(9, 166666)]
        wire = b''.join(map(http_chunk, frames))
        with TemporaryDirectory() as temp:
            destination = Path(temp) / 'capture'
            result = rc.write_h264_recording(ShortReads(wire), destination, 2)
            self.assertEqual((result['frames'], result['width'], result['height']), (2, 1280, 960))
            self.assertEqual(result['missed_frame_ids'], 1)
            self.assertEqual(result['max_capture_interval_us'], 66666)
            self.assertEqual((destination / 'video.h264').read_bytes(), b''.join(frames))
            rows = [json.loads(line) for line in (destination / 'frames.jsonl').read_text().splitlines()]
            self.assertEqual([row['frame_id'] for row in rows], [7, 9])
            self.assertEqual([row['offset'] for row in rows], [0, len(frames[0])])

    def test_h264_recording_rejects_bad_framing_and_incomplete_video(self):
        for wire in (b'20000100\r\n', b'3\r\nxx', b'1\r\nyxx'):
            with self.assertRaises((ValueError, EOFError)):
                list(rc.h264_chunks(io.BytesIO(wire)))
        first = h264_frame(1, 100000, keyframe=True)
        with TemporaryDirectory() as temp:
            destination = Path(temp) / 'capture'
            with self.assertRaisesRegex(EOFError, 'after 1 of 2 frames'):
                rc.write_h264_recording(io.BytesIO(http_chunk(first) + b'0\r\n\r\n'), destination, 2)
            self.assertEqual((destination / 'video.h264').read_bytes(), first)
            self.assertFalse((destination / 'summary.json').exists())

    def test_h264_recording_can_trigger_led_and_apply_fixed_exposure_calibration(self):
        frames = [h264_frame(7, 100000, keyframe=True), h264_frame(8, 133333)]
        wire = b''.join(map(http_chunk, frames))
        ready = []
        with TemporaryDirectory() as temp:
            directory = Path(temp)
            report = directory / 'calibration.json'
            report.write_text(json.dumps({'version': 1, 'width': 1280, 'height': 960, 'row': 480,
                                          'exposure_us': 20000, 'exposure_to_dma_us': 24000}))
            profile = rc.ExposureCalibration.load(report)
            result = rc.write_h264_recording(io.BytesIO(wire), directory / 'capture', 2,
                                              on_first_frame=ready.append, calibration=profile)
            rows = [json.loads(line) for line in (directory / 'capture' / 'frames.jsonl').read_text().splitlines()]
            self.assertEqual([frame.frame_id for frame in ready], [7])
            self.assertEqual([row['estimated_exposure_mid_us'] for row in rows], [76000, 109333])
            self.assertEqual([row['exposure_row'] for row in rows], [480, 480])
            self.assertEqual([row['dma_complete_us'] for row in rows], [100000, 133333])
            self.assertEqual(result['exposure_calibration']['exposure_to_dma_us'], 24000)
            with self.assertRaisesRegex(ValueError, 'differs from the LED calibration'):
                profile.midpoint_us(rc.decode_metadata(metadata()))
    def test_native_wav_decodes_and_timing_is_preserved(self):
        path = ROOT / 'build-host' / 'mic.wav'
        if not path.exists():
            self.skipTest('Run native tests to generate the C WAV vector')
        data = path.read_bytes()
        with patch.object(rc, 'urlopen', return_value=AudioReply(data)) as get:
            wav, meta = rc.capture_audio('http://camera', 100)
        get.assert_called_once_with('http://camera:82/audio.wav?duration_ms=100', timeout=5.1)
        self.assertEqual(wav, data)
        self.assertEqual(meta['boot_id'], '0123456789abcdef')
        self.assertEqual(meta['audio_read_end_us'] - meta['audio_read_start_us'], 100000)
        self.assertEqual(meta['sample_count'], 1600)
        with wave.open(io.BytesIO(wav), 'rb') as clip:
            self.assertEqual(clip.readframes(1), b'\x34\x12')
    def test_audio_rejects_bad_duration_wav_and_timing(self):
        with patch.object(rc, 'urlopen') as get:
            for duration in (99, 5001):
                with self.assertRaises(ValueError):
                    rc.capture_audio('http://camera', duration)
            get.assert_not_called()
        path = ROOT / 'build-host' / 'mic.wav'
        if not path.exists():
            self.skipTest('Run native tests to generate the C WAV vector')
        data = path.read_bytes()
        for reply in (AudioReply(data[:-1]), AudioReply(data + b'\0'),
                      AudioReply(b'FAIL' + data[4:]), AudioReply(data, end_us='1999999')):
            with patch.object(rc, 'urlopen', return_value=reply):
                with self.assertRaises(ValueError):
                    rc.capture_audio('http://camera', 100)
    def test_playback_posts_pcm_wav_at_requested_level(self):
        pcm = struct.pack('<3h', -32768, 0, 32767)
        with patch.object(rc, 'urlopen', return_value=io.BytesIO(
            b'{"samples_played":3,"sample_rate_hz":16000,"boot_id":"0123456789abcdef"}'
        )) as get:
            result = rc.play_audio('http://camera:80', pcm, volume=50)
        request = get.call_args.args[0]
        self.assertEqual(request.full_url, 'http://camera:82/speaker.wav')
        self.assertEqual(request.get_method(), 'POST')
        self.assertEqual(request.get_header('Content-type'), 'audio/wav')
        with wave.open(io.BytesIO(request.data), 'rb') as clip:
            self.assertEqual(clip.getparams()[:4], (1, 2, 16000, 3))
            self.assertEqual(struct.unpack('<3h', clip.readframes(3)), (-16384, 0, 16383))
        self.assertEqual(result['samples_played'], 3)
    def test_playback_tone_and_file_validation(self):
        pcm = rc.tone_pcm(440, 137)
        self.assertEqual(len(pcm), 2 * 2192)
        self.assertGreater(len(set(struct.iter_unpack('<h', pcm))), 10)
        with TemporaryDirectory() as directory:
            path = Path(directory) / 'cue.wav'
            for samples, rate in ((pcm, 16000), (pcm, 48000), (b'', 16000)):
                with wave.open(str(path), 'wb') as clip:
                    clip.setparams((1, 2, rate, 0, 'NONE', 'not compressed'))
                    clip.writeframes(samples)
                if samples and rate == 16000:
                    self.assertEqual(rc.load_playback_pcm(path), pcm)
                else:
                    with self.assertRaises(ValueError):
                        rc.load_playback_pcm(path)
        with patch.object(rc, 'urlopen') as get:
            for args in ((b'', 50), (pcm[:-1], 50), (pcm, 101), (bytes(160002), 50)):
                with self.assertRaises(ValueError):
                    rc.play_audio('http://camera', *args)
            get.assert_not_called()
        with patch.object(rc, 'urlopen', return_value=io.BytesIO(
            b'{"samples_played":1,"sample_rate_hz":16000}'
        )):
            with self.assertRaises(ValueError):
                rc.play_audio('http://camera', pcm)
    def test_jpeg_truncation_and_corrupt_lengths(self):
        data=jpeg()
        for n in range(70):
            with self.assertRaises(ValueError): rc.jpeg_metadata(data[:n])
        for length in (0,1,65535):
            with self.assertRaises(ValueError): rc.jpeg_metadata(data[:4]+struct.pack('>H',length)+data[6:])
    def test_multipart_short_reads_and_embedded_boundary(self):
        data=jpeg()+b'\r\n--robotcam\r\n'
        body=b'--robotcam\r\nContent-Type: image/jpeg\r\nContent-Length: '+str(len(data)).encode()+b'\r\n\r\n'+data+b'\r\n--robotcam--\r\n'
        self.assertEqual(list(rc.mjpeg_frames(ShortReads(body))),[data])
    def test_truncated_multipart(self):
        with self.assertRaises(EOFError): list(rc.mjpeg_frames(io.BytesIO(b'--robotcam\r\nContent-Length: 100\r\n\r\n1234')))
    def test_duplicate_and_oversized_lengths(self):
        for headers in (b'Content-Length: 4\r\nContent-Length: 4',b'Content-Length: 999999999',b'Content-Length: -1'):
            with self.assertRaises(ValueError): list(rc.mjpeg_frames(io.BytesIO(b'--robotcam\r\n'+headers+b'\r\n\r\n1234')))
    def test_order_and_reboot(self):
        order=rc.FrameOrder(); order.accept(rc.decode_metadata(metadata()))
        with self.assertRaises(ValueError): order.accept(rc.decode_metadata(metadata()))
        order.accept(rc.decode_metadata(metadata(1,2)))
    def test_invalid_time_order(self):
        data=bytearray(metadata()); data[48:56]=struct.pack('>Q',109)
        with self.assertRaises(ValueError): rc.decode_metadata(data)
    def test_fuzz_parsers_are_bounded(self):
        rng=random.Random(12)
        for _ in range(300):
            data=bytes(rng.randrange(256) for _ in range(rng.randrange(300)))
            for parser in (rc.jpeg_metadata,rc.h264_sei_metadata):
                try: parser(data)
                except ValueError: pass

if __name__=='__main__': unittest.main()
