"""Record the camera's experimental H.264 RTP/UDP stream and its frame timestamps."""

from __future__ import annotations

import argparse
from contextlib import contextmanager
from dataclasses import asdict, dataclass
from http.client import parse_headers
import json
from pathlib import Path
import socket
import struct
import time
from urllib.parse import urlsplit

from robotcam import (ExposureCalibration, MAX_FRAME, _read_exact, camera_endpoint, h264_sei_metadata,
                      write_h264_access_units)

RTP_HEADER = struct.Struct('!BBHII')
RTP_H264_TYPE = 96
RTP_PACKET_BYTES = 1200
START_CODE = b'\x00\x00\x00\x01'


@dataclass
class RtpStats:
    packets: int = 0
    sequence_gaps: int = 0
    late_or_duplicate_packets: int = 0
    malformed_packets: int = 0
    incomplete_access_units: int = 0
    skipped_until_keyframe: int = 0


class H264RtpReceiver:
    """Reassemble the camera's single-NAL and FU-A packets without a reorder buffer."""

    def __init__(self, ssrc: int):
        self.ssrc = ssrc
        self.stats = RtpStats()
        self.expected_sequence: int | None = None
        self.needs_keyframe = True
        self.reset_access_unit()

    def reset_access_unit(self, timestamp: int | None = None) -> None:
        self.timestamp = timestamp
        self.access_unit = bytearray()
        self.nal_types: set[int] = set()
        self.fragment_header: int | None = None
        self.tainted = False

    def append_payload(self, payload: bytes) -> bool:
        if (payload[0] & 0x80) or len(self.access_unit) + len(payload) + 4 > MAX_FRAME:
            return False
        # Source Robotics' metadata SEI is the first NAL of every access unit.
        if not self.access_unit:
            try:
                h264_sei_metadata(payload)
            except ValueError:
                return False

        nal_type = payload[0] & 31
        if 1 <= nal_type <= 23 and self.fragment_header is None:
            self.access_unit.extend(START_CODE)
            self.access_unit.extend(payload)
            self.nal_types.add(nal_type)
            return True
        if nal_type != 28 or len(payload) < 3:
            return False

        fragment = payload[1]
        first = bool(fragment & 0x80)
        last = bool(fragment & 0x40)
        nal_type = fragment & 31
        header = (payload[0] & 0xe0) | nal_type
        if (first and last) or (fragment & 0x20) or not 1 <= nal_type <= 23:
            return False
        if first:
            if self.fragment_header is not None:
                return False
            self.access_unit.extend(START_CODE)
            self.access_unit.append(header)
            self.nal_types.add(nal_type)
            self.fragment_header = header
        elif self.fragment_header != header:
            return False
        self.access_unit.extend(payload[2:])
        if last:
            self.fragment_header = None
        return True

    def push(self, packet: bytes) -> bytes | None:
        if not RTP_HEADER.size < len(packet) <= RTP_PACKET_BYTES:
            self.stats.malformed_packets += 1
            return None
        flags, marker_type, sequence, timestamp, ssrc = RTP_HEADER.unpack_from(packet)
        if flags != 0x80 or marker_type & 0x7f != RTP_H264_TYPE or ssrc != self.ssrc:
            self.stats.malformed_packets += 1
            return None

        self.stats.packets += 1
        gap = (sequence - self.expected_sequence) & 0xffff if self.expected_sequence is not None else 0
        if gap >= 0x8000:
            self.stats.late_or_duplicate_packets += 1
            return None
        self.expected_sequence = (sequence + 1) & 0xffff
        if timestamp != self.timestamp:
            if self.timestamp is not None:
                self.stats.incomplete_access_units += 1
                self.needs_keyframe = True
            self.reset_access_unit(timestamp)
        elif gap:
            self.tainted = True
        if gap:
            self.stats.sequence_gaps += gap
            self.needs_keyframe = True
        if not self.tainted and not self.append_payload(packet[RTP_HEADER.size:]):
            self.stats.malformed_packets += 1
            self.tainted = True
        if not marker_type & 0x80:
            return None

        frame = None
        if self.tainted or self.fragment_header is not None:
            self.stats.incomplete_access_units += 1
            self.needs_keyframe = True
        elif self.needs_keyframe and not {5, 7, 8}.issubset(self.nal_types):
            self.stats.skipped_until_keyframe += 1
        else:
            frame = bytes(self.access_unit)
            self.needs_keyframe = False
        self.reset_access_unit()
        return frame


@contextmanager
def rtp_source(base: str):
    url = urlsplit(camera_endpoint(base, '/video.rtp', stream=True))
    with socket.create_connection((url.hostname, url.port), timeout=5) as control, control.makefile('rb') as reply:
        with socket.socket(control.family, socket.SOCK_DGRAM) as udp:
            address, _, *scope = control.getsockname()
            udp.bind((address, 0, *scope))
            udp.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024 * 1024)
            udp.settimeout(4)
            port = udp.getsockname()[1]
            request = f'GET {url.path}?port={port} HTTP/1.1\r\nHost: {url.netloc}\r\n\r\n'
            control.sendall(request.encode('ascii'))
            status = reply.readline(256)
            if not status.startswith(b'HTTP/1.1 200 '):
                raise ValueError(f'Could not start RTP stream ({status.decode("ascii", errors="replace").strip()})')
            headers = parse_headers(reply)
            size = int(headers.get('Content-Length', '0'))
            if headers.get_content_type() != 'application/json' or not 0 < size <= 512:
                raise ValueError('Unexpected RTP setup response')
            setup = json.loads(_read_exact(reply, size))
            ssrc, source_port = setup['ssrc'], setup['source_port']
            if type(ssrc) is not int or not 0 <= ssrc <= 0xffffffff:
                raise ValueError('Invalid RTP source identifier')
            if type(source_port) is not int or not 1 <= source_port <= 65535:
                raise ValueError('Invalid RTP source port')
            peer, _, *scope = control.getpeername()
            udp.connect((peer, source_port, *scope))
            udp.send(struct.pack('!I', ssrc))
            receiver = H264RtpReceiver(ssrc)

            def images():
                last_frame_ns = time.perf_counter_ns()
                while True:
                    packet = udp.recv(RTP_PACKET_BYTES + 1)
                    now_ns = time.perf_counter_ns()
                    frame = receiver.push(packet)
                    if frame is not None:
                        last_frame_ns = now_ns
                        yield frame, now_ns
                    elif now_ns - last_frame_ns > 5_000_000_000:
                        raise TimeoutError('No complete decodable RTP access unit for five seconds')

            yield images(), receiver


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('url', help='Camera origin, for example http://192.168.1.50')
    parser.add_argument('--frames', type=int, default=900)
    parser.add_argument('--output', type=Path, required=True, help='New recording directory')
    parser.add_argument('--calibration', type=Path, help='Saved exposure timing calibration')
    args = parser.parse_args()
    if args.frames < 1 or args.output.exists():
        parser.error('Choose a positive frame count and a new recording directory')

    try:
        calibration = ExposureCalibration.load(args.calibration) if args.calibration else None
        with rtp_source(args.url) as (frames, receiver):
            try:
                report = write_h264_access_units(frames, args.output, args.frames, calibration=calibration)
            finally:
                stats = asdict(receiver.stats)
                if args.output.is_dir():
                    (args.output / 'rtp.json').write_text(json.dumps(stats, indent=2) + '\n', encoding='utf-8')
        print(json.dumps({**report, 'rtp': stats}, indent=2))
    except (OSError, EOFError, ValueError, KeyError) as exc:
        parser.error(str(exc))


if __name__ == '__main__':
    main()
