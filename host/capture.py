"""Read frames from USB webcams, recordings, network streams and JPEG endpoints."""

from __future__ import annotations

import argparse
from contextlib import closing, nullcontext
from dataclasses import asdict, dataclass
from itertools import islice
import json
from pathlib import Path
import time
from typing import Iterator
from urllib.parse import urlsplit
from urllib.request import ProxyHandler, build_opener
from uuid import uuid4

import cv2
import numpy as np
from numpy.typing import NDArray

from robotcam import MAX_FRAME, Metadata, MissingCameraMetadata, jpeg_metadata


@dataclass(frozen=True, eq=False)
class Frame:
    """One 8-bit BGR image and the host performance counter reading on receipt."""

    pixels: NDArray[np.uint8]
    host_received_perf_counter_ns: int
    device_metadata: Metadata | None = None
    original_jpeg: bytes | None = None
    synthetic: bool | None = None


def checked_url(address: str, schemes: tuple[str, ...]) -> str:
    parsed = urlsplit(address)
    if parsed.scheme not in schemes or not parsed.hostname:
        raise ValueError(f'Expected a URL with scheme {", ".join(schemes)} and a host')
    return address


def decode_jpeg(payload: bytes, received_ns: int, *, synthetic: bool | None = None) -> Frame:
    if len(payload) > MAX_FRAME:
        raise ValueError('JPEG exceeds the 4 MiB capture limit')
    try:
        metadata = jpeg_metadata(payload)
    except MissingCameraMetadata:
        metadata = None
    pixels = cv2.imdecode(np.frombuffer(payload, dtype=np.uint8),
                         cv2.IMREAD_COLOR | cv2.IMREAD_IGNORE_ORIENTATION)
    if pixels is None:
        raise ValueError('Could not decode the JPEG image')
    if metadata is not None and pixels.shape[:2] != (metadata.height, metadata.width):
        raise ValueError('JPEG dimensions disagree with the camera record')
    return Frame(pixels, received_ns, metadata, payload, synthetic)


def fetch_snapshot(address: str) -> Frame:
    """Fetch one JPEG from a camera on the local network."""
    opener = build_opener(ProxyHandler({}))
    with opener.open(checked_url(address, ('http', 'https')), timeout=5) as response:
        payload = response.read(MAX_FRAME + 1)
        received_ns = time.perf_counter_ns()
        synthetic = True if response.headers.get('X-Image-Source') == 'synthetic-test-chart' else None
    return decode_jpeg(payload, received_ns, synthetic=synthetic)


def video_frames(source: int | Path | str) -> Iterator[Frame]:
    """Read a webcam index, recording path or stream URL. Close when finished."""
    if isinstance(source, int):
        if source < 0:
            raise ValueError('Webcam index must be zero or greater')
        capture = cv2.VideoCapture(source)
        label = f'webcam {source}'
    elif isinstance(source, Path):
        if not source.is_file():
            raise ValueError(f'Video file does not exist: {source}')
        capture = cv2.VideoCapture(str(source), cv2.CAP_FFMPEG)
        label = 'recording'
    else:
        address = checked_url(source, ('rtsp', 'http', 'https'))
        timeouts = [cv2.CAP_PROP_OPEN_TIMEOUT_MSEC, 5000,
                    cv2.CAP_PROP_READ_TIMEOUT_MSEC, 5000]
        capture = cv2.VideoCapture(address, cv2.CAP_FFMPEG, timeouts)
        label = 'network stream'
    try:
        if not capture.isOpened():
            raise OSError(f'Could not open {label}')
        while True:
            ok, pixels = capture.read()
            received_ns = time.perf_counter_ns()
            if not ok or pixels is None or pixels.size == 0:
                if isinstance(source, Path):
                    return
                raise OSError(f'{label} stopped delivering frames')
            if pixels.ndim == 2 and pixels.dtype == np.uint8:
                pixels = cv2.cvtColor(pixels, cv2.COLOR_GRAY2BGR)
            if pixels.ndim != 3 or pixels.shape[2] != 3 or pixels.dtype != np.uint8:
                raise ValueError(f'{label} did not provide an 8-bit color image')
            yield Frame(pixels, received_ns)
    finally:
        capture.release()


def save_capture(frame: Frame, directory: Path, stem: str, source: str) -> dict:
    jpeg = frame.original_jpeg
    if jpeg is None:
        ok, encoded = cv2.imencode('.jpg', frame.pixels, [cv2.IMWRITE_JPEG_QUALITY, 95])
        if not ok:
            raise ValueError('Could not save the captured image as JPEG')
        jpeg = encoded.tobytes()
    directory.mkdir(parents=True, exist_ok=True)
    image_path = directory / f'{stem}.jpg'
    image_path.write_bytes(jpeg)
    record = {
        'image': image_path.name,
        'source': source,
        'width': frame.pixels.shape[1],
        'height': frame.pixels.shape[0],
        'synthetic': frame.synthetic,
        'host_received_perf_counter_ns': frame.host_received_perf_counter_ns,
        'device_metadata': asdict(frame.device_metadata) if frame.device_metadata else None,
    }
    (directory / f'{stem}.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8')
    return record


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sources = parser.add_mutually_exclusive_group(required=True)
    sources.add_argument('--webcam', type=int, metavar='INDEX', help='USB or built-in webcam index')
    sources.add_argument('--video', type=Path, metavar='FILE', help='Recorded video file')
    sources.add_argument('--stream', metavar='URL', help='RTSP or HTTP video stream')
    sources.add_argument('--snapshot', metavar='URL', help='HTTP JPEG endpoint')
    parser.add_argument('--frames', type=int, default=1, help='Number of frames to save (default: 1)')
    parser.add_argument('--output', type=Path, default=Path('captures'), help='Capture directory')
    args = parser.parse_args()
    if args.frames < 1:
        parser.error('--frames must be positive')
    source_name, source = next((name, value) for name, value in vars(args).items()
                               if name in ('webcam', 'video', 'stream', 'snapshot') and value is not None)
    if source_name == 'snapshot' and args.frames != 1:
        parser.error('--snapshot saves one frame per request')
    session = uuid4().hex[:12]
    count = 0
    try:
        if source_name == 'snapshot':
            frames = nullcontext(iter((fetch_snapshot(source),)))
        else:
            frames = closing(video_frames(source))
        with frames as images:
            for count, frame in enumerate(islice(images, args.frames), start=1):
                record = save_capture(frame, args.output, f'{session}-{count:06d}', source_name)
                print(json.dumps(record))
        if count < args.frames:
            raise OSError(f'Read {count} of {args.frames} requested frames')
    except (OSError, ValueError, cv2.error) as error:
        parser.exit(1, f'Capture failed: {error}\n')


if __name__ == '__main__':
    main()
