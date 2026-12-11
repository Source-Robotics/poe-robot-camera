from io import BytesIO
import struct
import unittest

from test_host import ROOT, h264_frame
from robotcam import h264_sei_metadata
from rtp import H264RtpReceiver, RTP_HEADER, START_CODE


SSRC = 0xabcdef01


def packets_for(frame_id: int, sequence: int, keyframe: bool = False) -> list[bytes]:
    _, *units = h264_frame(frame_id, frame_id * 33333, keyframe).split(START_CODE)
    return [RTP_HEADER.pack(0x80, 0xe0 if i == len(units) - 1 else 0x60,
                            (sequence + i) & 0xffff, frame_id * 3000, SSRC) + nal
            for i, nal in enumerate(units)]


class RtpTests(unittest.TestCase):
    def test_native_packetizer_fragments_and_wraps(self):
        vector = ROOT / 'build-host' / 'rtp.bin'
        if not vector.exists():
            self.skipTest('Run native tests to generate the RTP vector')
        data = BytesIO(vector.read_bytes())
        packets = [data.read(struct.unpack('!H', length)[0]) for length in iter(lambda: data.read(2), b'')]
        headers = [RTP_HEADER.unpack_from(packet) for packet in packets]
        self.assertEqual(headers, [(0x80, 96, seq, 0x12345678, SSRC) for seq in (65534, 65535, 0, 1)] +
                         [(0x80, 224, 2, 0x12345678, SSRC)])
        self.assertEqual(len(packets[-2]), 1200)
        self.assertEqual(packets[-2][12:14], b'\x7c\x85')
        self.assertEqual(packets[-1][12:14], b'\x7c\x45')

        receiver = H264RtpReceiver(SSRC)
        outputs = [receiver.push(packet) for packet in packets]
        self.assertEqual(outputs[:-1], [None] * 4)
        _, sei, sps, pps, idr = outputs[-1].split(START_CODE)
        self.assertEqual(h264_sei_metadata(sei).frame_id, 42)
        self.assertEqual((sps, pps, idr), (b'\x67\x80', b'\x68\x80', b'\x65' + b'\xab' * 1200))
        self.assertEqual(receiver.stats.sequence_gaps, 0)

    def test_lost_marker_and_late_packet_recover_at_keyframe(self):
        receiver = H264RtpReceiver(SSRC)
        keyframe = packets_for(1, 10, keyframe=True)
        missing_marker = packets_for(2, 14)
        predictive = packets_for(3, 16)
        recovery = packets_for(4, 18, keyframe=True)
        stream = keyframe + missing_marker[:1] + predictive + missing_marker[1:] + recovery
        frames = [result for packet in stream if (result := receiver.push(packet)) is not None]
        self.assertEqual(frames, [h264_frame(1, 33333, True), h264_frame(4, 133332, True)])
        self.assertEqual(receiver.stats.sequence_gaps, 1)
        self.assertEqual(receiver.stats.late_or_duplicate_packets, 1)
        self.assertEqual(receiver.stats.incomplete_access_units, 1)
        self.assertEqual(receiver.stats.skipped_until_keyframe, 1)

    def test_lost_first_packet_prevents_partial_frame(self):
        receiver = H264RtpReceiver(SSRC)
        keyframe = packets_for(1, 8, keyframe=True)
        for packet in keyframe:
            receiver.push(packet)
        recovery = packets_for(2, 12, keyframe=True)
        self.assertTrue(all(receiver.push(packet) is None for packet in recovery[1:]))
        self.assertEqual(receiver.stats.incomplete_access_units, 1)
        self.assertEqual(receiver.stats.sequence_gaps, 1)
