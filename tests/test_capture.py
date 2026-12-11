from contextlib import closing
import importlib.util
import json
from pathlib import Path
import struct
import sys
from tempfile import TemporaryDirectory
import unittest

HOST = Path(__file__).resolve().parents[1] / 'host'
sys.path.insert(0, str(HOST))
import robotcam

CAPTURE_AVAILABLE = importlib.util.find_spec('cv2') is not None and importlib.util.find_spec('numpy') is not None
if CAPTURE_AVAILABLE:
    import cv2
    import numpy as np
    import capture


@unittest.skipUnless(CAPTURE_AVAILABLE, 'Install host/requirements-capture.txt for camera input tests')
class CaptureTests(unittest.TestCase):
    def setUp(self):
        pixels = np.full((24, 32, 3), (55, 85, 140), dtype=np.uint8)
        ok, data = cv2.imencode('.jpg', pixels)
        self.assertTrue(ok)
        self.jpeg = data.tobytes()

    def with_record(self, width=32, height=24, version=1):
        meta = robotcam.META.pack(robotcam.MAGIC, version, 15, 64, 10, 4, 200, 220, 400, 5000, width, height)
        return self.jpeg[:2] + b'\xff\xef' + struct.pack('>H', len(meta) + 2) + meta + self.jpeg[2:]

    def test_plain_jpeg_saves_with_unknown_device_timing(self):
        frame = capture.decode_jpeg(self.jpeg, 123, synthetic=True)
        with TemporaryDirectory() as output:
            folder = Path(output)
            capture.save_capture(frame, folder, 'plain', 'snapshot')
            record = json.loads((folder / 'plain.json').read_text(encoding='utf-8'))
            self.assertIsNone(record['device_metadata'])
            self.assertTrue(record['synthetic'])
            self.assertEqual(record['host_received_perf_counter_ns'], 123)
            self.assertEqual((record['width'], record['height']), (32, 24))
            self.assertEqual((folder / 'plain.jpg').read_bytes(), self.jpeg)

    def test_our_jpeg_preserves_frame_record_and_original_bytes(self):
        jpeg = self.with_record()
        frame = capture.decode_jpeg(jpeg, 456)
        self.assertEqual(frame.pixels.shape, (24, 32, 3))
        self.assertEqual(frame.device_metadata.frame_id, 4)
        with TemporaryDirectory() as output:
            folder = Path(output)
            capture.save_capture(frame, folder, 'device', 'snapshot')
            record = json.loads((folder / 'device.json').read_text(encoding='utf-8'))
            self.assertEqual(record['device_metadata']['dma_complete_us'], 200)
            self.assertEqual(record['host_received_perf_counter_ns'], 456)
            self.assertEqual((folder / 'device.jpg').read_bytes(), jpeg)

    def test_invalid_camera_record_is_not_treated_as_missing(self):
        for jpeg in (self.with_record(version=2), self.with_record(width=100), b'not a JPEG'):
            with self.assertRaises(ValueError):
                capture.decode_jpeg(jpeg, 1)

    def test_replay_reads_distinct_images_then_ends(self):
        with TemporaryDirectory() as output:
            clip = Path(output) / 'capture-test.avi'
            writer = cv2.VideoWriter(str(clip), cv2.VideoWriter_fourcc(*'MJPG'), 10, (32, 24))
            self.assertTrue(writer.isOpened())
            try:
                writer.write(np.full((24, 32, 3), 30, dtype=np.uint8))
                writer.write(np.full((24, 32, 3), 145, dtype=np.uint8))
            finally:
                writer.release()
            with closing(capture.video_frames(clip)) as frames:
                first, second = list(frames)
            self.assertLess(float(first.pixels.mean()), 35)
            self.assertGreater(float(second.pixels.mean()), 140)
            self.assertIsNone(second.device_metadata)
            self.assertGreaterEqual(second.host_received_perf_counter_ns, first.host_received_perf_counter_ns)


if __name__ == '__main__':
    unittest.main()
