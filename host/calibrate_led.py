"""Measure the exposure timestamp of one image row using a GPIO20 calibration LED."""

from __future__ import annotations

import argparse
from bisect import bisect_left
from dataclasses import dataclass, fields
import json
from pathlib import Path
from statistics import median, quantiles
from urllib.error import HTTPError
from urllib.request import Request, urlopen

from robotcam import FrameOrder, Metadata, camera_endpoint, record_h264

RECORD_FRAMES = 720
# Allow 120 ms for a switch to appear in the captured image. The firmware
# leaves at least 170 ms between switches, so there is also a steady plateau.
SETTLE_US = 120_000
MIN_TRANSITIONS = 20


@dataclass(frozen=True)
class Edge:
    before_us: int
    after_us: int
    on: bool


def led_request(url: str, method: str = 'GET') -> dict:
    request = Request(camera_endpoint(url, '/calibration/led'), method=method)
    try:
        with urlopen(request, timeout=5) as reply:
            run = json.load(reply)
    except HTTPError as exc:
        if exc.code == 404:
            raise ValueError('Install the firmware with LED calibration support first') from exc
        detail = exc.read(256).decode('utf-8', errors='replace')
        raise ValueError(f'Camera LED request returned HTTP {exc.code}: {detail}') from exc
    if not isinstance(run, dict) or type(run.get('run_id')) is not int:
        raise ValueError('Invalid LED calibration response')
    return run


def capture(url: str, directory: Path) -> None:
    if directory.exists():
        raise FileExistsError(f'Choose a new recording directory. {directory} already exists')
    run = None

    def start(first: Metadata) -> None:
        nonlocal run
        if not first.fixed_exposure:
            raise ValueError('Use a fixed sensor exposure for LED calibration')
        run = led_request(url, 'POST')
        if run.get('boot_id') != f'{first.boot_id:016x}' or run.get('status') != 'running':
            raise ValueError('Camera restarted or did not start the LED run')

    record_h264(url, directory, RECORD_FRAMES, on_first_frame=start)
    result = led_request(url)
    if run is None or any(result.get(key) != run.get(key) for key in ('boot_id', 'run_id')):
        raise ValueError('Camera restarted or another LED run replaced the current one')
    with (directory / 'led_edges.json').open('x', encoding='utf-8') as output:
        json.dump(result, output, indent=2)
        output.write('\n')


def load_frames(directory: Path) -> list[Metadata]:
    order = FrameOrder()
    names = [field.name for field in fields(Metadata)]
    frames = []
    with (directory / 'frames.jsonl').open(encoding='utf-8') as index:
        for line in index:
            record = json.loads(line)
            frame = Metadata(**{name: record[name] for name in names})
            if not frame.dma_valid or not frame.fixed_exposure:
                raise ValueError('Every frame needs a DMA timestamp and fixed exposure')
            if frames and (frame.boot_id, frame.width, frame.height, frame.exposure_us) != (
                frames[0].boot_id, frames[0].width, frames[0].height, frames[0].exposure_us
            ):
                raise ValueError('Recording changes camera boot, resolution or exposure')
            order.accept(frame)
            frames.append(frame)
    if not frames:
        raise ValueError('No frame timestamps in the recording')
    return frames


def load_edges(directory: Path, boot_id: int) -> tuple[dict, list[Edge]]:
    run = json.loads((directory / 'led_edges.json').read_text(encoding='utf-8'))
    if run['boot_id'] != f'{boot_id:016x}' or run['status'] != 'complete':
        raise ValueError('The recording needs a complete LED run from the same camera boot')
    edges = [Edge(**event) for event in run['edges']]
    if len(edges) < 2 * MIN_TRANSITIONS or len(edges) % 2:
        raise ValueError('Incomplete LED switch log')
    for i, edge in enumerate(edges):
        if not (type(edge.on) is bool and edge.on == (i % 2 == 0) and 0 < edge.before_us <= edge.after_us):
            raise ValueError('Invalid LED switch log')
        if i and edge.before_us - edges[i - 1].after_us <= SETTLE_US:
            raise ValueError('LED switches are too close to measure distinct transitions')
    return run, edges


def read_brightness(path: Path, frames: list[Metadata], roi: tuple[int, int, int]) -> list[float]:
    import cv2

    x, row, width = roi
    video = cv2.VideoCapture(str(path), cv2.CAP_FFMPEG)
    values = []
    try:
        if not video.isOpened():
            raise ValueError(f'Could not decode {path}')
        # The board emits baseline H.264 in capture order. The index has one
        # DMA timestamp per access unit, including when input frames were skipped.
        for frame in frames:
            ok, image = video.read()
            if not ok or image.shape[:2] != (frame.height, frame.width):
                raise ValueError('Decoded video does not match the H.264 frame index')
            blue, green, red, _ = cv2.mean(image[row:row + 1, x:x + width])
            values.append(0.114 * blue + 0.587 * green + 0.299 * red)
        if video.read()[0]:
            raise ValueError('Decoded video contains more frames than the index')
    finally:
        video.release()
    return values


def fit_delay(times: list[int], brightness: list[float], edges: list[Edge]) -> dict:
    if times[0] >= edges[0].before_us or times[-1] < edges[-1].after_us + SETTLE_US:
        raise ValueError('The recording must cover the entire LED run')

    stable = {False: [], True: []}
    windows = []
    for i, edge in enumerate(edges):
        # Use the known off/on plateaus to measure contrast without assuming a gamma curve.
        first = bisect_left(times, edge.before_us) - 1
        last = bisect_left(times, edge.after_us + SETTLE_US)
        next_edge = edges[i + 1].before_us if i + 1 < len(edges) else times[-1] + 1
        end = bisect_left(times, next_edge)
        stable[edge.on].extend(brightness[last:end])
        if first >= 0 and last < end:
            windows.append((first, last, edge))

    if min(map(len, stable.values())) < MIN_TRANSITIONS:
        raise ValueError('Too few steady LED samples in the video')
    off_high = quantiles(stable[False], n=10, method='inclusive')[8]
    on_low = quantiles(stable[True], n=10, method='inclusive')[0]
    if on_low - off_high < 8:
        raise ValueError('LED contrast is too low or inconsistent in the selected row. Adjust the lit patch or ROI')
    threshold = (off_high + on_low) / 2

    brackets = {False: [], True: []}
    for first, last, edge in windows:
        levels = [value >= threshold for value in brightness[first:last + 1]]
        if levels[0] == edge.on or levels[-1] != edge.on:
            continue
        index = levels.index(edge.on)
        if any(level != edge.on for level in levels[index:]):
            continue
        # The threshold crossing is between the prior and next image timestamps.
        # Use both sides of the GPIO write bracket to allow for its execution time.
        brackets[edge.on].append((times[first + index - 1] - edge.after_us,
                                  times[first + index] - edge.before_us))

    intervals = {}
    for on, name in ((True, 'rising'), (False, 'falling')):
        samples = brackets[on]
        if len(samples) < MIN_TRANSITIONS:
            raise ValueError(f'Too few clean {name} LED transitions. Keep the camera and lighting steady')
        # Ignore the most extreme bounds from a few noisy transitions.
        trim = len(samples) // 25
        lower = max(0, sorted(start for start, _ in samples)[-1 - trim])
        upper = min(SETTLE_US, sorted(end for _, end in samples)[trim])
        if lower > upper:
            raise ValueError(f'Inconsistent {name} transition timing. Check the lighting and LED placement')
        intervals[name] = {'lower_us': lower, 'upper_us': upper, 'transitions': len(samples)}

    # A monotonic tone curve shifts an intensity threshold in opposite time
    # directions for turning on and off. Their average estimates mid-exposure.
    lower = sum(i['lower_us'] for i in intervals.values()) / 2
    upper = sum(i['upper_us'] for i in intervals.values()) / 2
    return {'exposure_to_dma_us': round((lower + upper) / 2),
            'observed_interval_us': [lower, upper],
            'contrast_8bit': round(median(stable[True]) - median(stable[False]), 2),
            'max_gpio_write_us': max(edge.after_us - edge.before_us for edge in edges), **intervals}


def fit(directory: Path, roi: tuple[int, int, int] | None) -> dict:
    frames = load_frames(directory)
    first = frames[0]
    run, edges = load_edges(directory, first.boot_id)
    if roi is None:
        width = min(first.width, 96)
        roi = ((first.width - width) // 2, first.height // 2, width)
    x, row, width = roi
    if not (0 <= x < x + width <= first.width and 0 <= row < first.height):
        raise ValueError('ROI X, ROW and WIDTH must select a horizontal strip inside the image')
    brightness = read_brightness(directory / 'video.h264', frames, roi)
    timing = fit_delay([frame.dma_complete_us for frame in frames], brightness, edges)
    return {'version': 1, 'source_boot_id': run['boot_id'], 'source_run_id': run['run_id'],
            'width': first.width, 'height': first.height, 'exposure_us': first.exposure_us,
            'row': row, 'roi_x': x, 'roi_width': width, **timing}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='command', required=True)
    record = commands.add_parser('capture', help='record timed LED flashes over Ethernet and fit exposure timing')
    record.add_argument('url', help='http://camera-ip')
    record.add_argument('--output', type=Path, required=True, help='new recording directory')
    analyze = commands.add_parser('fit', help='fit timing again using a different strip in a saved LED run')
    analyze.add_argument('directory', type=Path)
    analyze.add_argument('--output', type=Path, help='new calibration JSON file')
    for command in (record, analyze):
        command.add_argument('--roi', nargs=3, type=int, metavar=('X', 'ROW', 'WIDTH'),
                             help='horizontal strip in pixels, default center 96 pixels of the middle row')
    args = parser.parse_args()
    directory = args.output if args.command == 'capture' else args.directory
    result = args.output if args.command == 'fit' and args.output else directory / 'calibration.json'
    try:
        import cv2  # Check the decoder dependency before triggering the LED.
    except ImportError:
        parser.error('Install host/requirements-capture.txt before calibrating')
    try:
        if result.exists():
            raise ValueError(f'Choose a new calibration file. {result} already exists')
        if args.command == 'capture':
            capture(args.url, directory)
        report = fit(directory, tuple(args.roi) if args.roi else None)
        with result.open('x', encoding='utf-8') as output:
            json.dump(report, output, indent=2)
            output.write('\n')
        print(json.dumps(report, indent=2))
    except (OSError, EOFError, ValueError, KeyError, TypeError, cv2.error) as exc:
        parser.error(str(exc))


if __name__ == '__main__':
    main()
