"""Raw-frame receiver and metadata decoder for the robot camera prototype.

Standard-library Ethernet video, WAV recording and playback. USB raw packet capture uses
PyAV on Linux (V4L2). This program never issues robot motion commands.
"""
from __future__ import annotations
import argparse
from dataclasses import asdict, dataclass
from http.client import parse_headers
import io
import json
import math
from pathlib import Path
import re
import socket
import struct
import time
from typing import BinaryIO, Callable, Iterator
from urllib.error import HTTPError
from urllib.request import Request, urlopen
from urllib.parse import urlsplit, urlunsplit
import wave

MAGIC=b'SRCAM001'
META=struct.Struct('>8sHHIQQQQQIHH')
UUID=bytes.fromhex('535243414d45524154494d4530303031')
MAX_FRAME=4*1024*1024
AUDIO_RATE_HZ = 16_000
AUDIO_MIN_MS = 100
AUDIO_MAX_MS = 5_000
MAX_AUDIO_FRAMES = AUDIO_RATE_HZ * AUDIO_MAX_MS // 1000

class MissingCameraMetadata(ValueError):
    """The JPEG has no Source Robotics frame record."""

@dataclass(frozen=True)
class Metadata:
    flags:int
    boot_id:int
    frame_id:int
    dma_complete_us:int
    dequeue_us:int
    encode_done_us:int
    exposure_us:int
    width:int
    height:int

    @property
    def dma_valid(self)->bool:
        return bool(self.flags&1)

    @property
    def fixed_exposure(self) -> bool:
        return bool(self.flags & 2) and self.exposure_us > 0


@dataclass(frozen=True)
class ExposureCalibration:
    width: int
    height: int
    exposure_us: int
    row: int
    exposure_to_dma_us: int

    @classmethod
    def load(cls, path: Path) -> ExposureCalibration:
        report = json.loads(path.read_text(encoding='utf-8'))
        if not isinstance(report, dict) or report.get('version') != 1:
            raise ValueError('Unsupported LED calibration report')
        keys = ('width', 'height', 'exposure_us', 'row', 'exposure_to_dma_us')
        values = [report.get(key) for key in keys]
        if any(type(value) is not int for value in values):
            raise ValueError('Invalid LED calibration report')
        profile = cls(*values)
        if not (profile.width > 0 and 0 <= profile.row < profile.height and
                profile.exposure_us > 0 and profile.exposure_to_dma_us > 0):
            raise ValueError('Invalid LED calibration dimensions or times')
        return profile

    def midpoint_us(self, frame: Metadata) -> int:
        if not frame.fixed_exposure or (frame.width, frame.height, frame.exposure_us) != (
            self.width, self.height, self.exposure_us
        ):
            raise ValueError('Recording resolution or fixed exposure differs from the LED calibration')
        return frame.dma_complete_us - self.exposure_to_dma_us


def decode_metadata(data:bytes)->Metadata:
    if len(data)!=META.size:
        raise ValueError('Invalid metadata length')
    magic,version,flags,length,*values=META.unpack(data)
    if magic!=MAGIC or version!=1 or length!=META.size:
        raise ValueError('Unsupported camera metadata')
    m=Metadata(flags,*values)
    if not m.width or not m.height or m.encode_done_us<m.dequeue_us:
        raise ValueError('Invalid dimensions/timestamp order')
    if m.dma_valid and m.dequeue_us<m.dma_complete_us:
        raise ValueError('DMA timestamp follows dequeue')
    return m

def jpeg_metadata(data:bytes)->Metadata:
    if not data.startswith(b'\xff\xd8'):
        raise ValueError('Not a JPEG image')
    pos=2
    while pos<len(data):
        if data[pos]!=255:
            raise ValueError('Invalid JPEG marker')
        while pos<len(data) and data[pos]==255:
            pos+=1
        if pos>=len(data): break
        marker=data[pos]; pos+=1
        if marker in (0xda,0xd9): break
        if marker==1 or 0xd0<=marker<=0xd8: continue
        if pos+2>len(data): raise ValueError('Truncated JPEG segment')
        length=int.from_bytes(data[pos:pos+2],'big')
        if length<2 or pos+length>len(data): raise ValueError('Invalid JPEG segment length')
        payload=data[pos+2:pos+length]
        if marker==0xef and payload.startswith(MAGIC): return decode_metadata(payload)
        pos+=length
    raise MissingCameraMetadata('No robot camera metadata in JPEG')

def h264_sei_metadata(nal:bytes)->Metadata:
    if not nal or nal[0]&31!=6: raise ValueError('Not an SEI NAL')
    rbsp=bytearray(); zeros=0
    for x in nal[1:]:
        if zeros>=2 and x==3: zeros=0; continue
        rbsp.append(x); zeros=zeros+1 if x==0 else 0
    i=0
    while i<len(rbsp) and rbsp[i]!=0x80:
        kind=0
        while i<len(rbsp) and rbsp[i]==255: kind+=255; i+=1
        if i>=len(rbsp): break
        kind+=rbsp[i]; i+=1
        size=0
        while i<len(rbsp) and rbsp[i]==255: size+=255; i+=1
        if i>=len(rbsp): break
        size+=rbsp[i]; i+=1
        if i+size>len(rbsp): raise ValueError('Truncated SEI payload')
        payload=bytes(rbsp[i:i+size]); i+=size
        if kind==5 and payload[:16]==UUID: return decode_metadata(payload[16:])
    raise ValueError('No robot camera metadata in SEI')

def _read_exact(stream:BinaryIO,size:int)->bytes:
    chunks=[]
    while size:
        data=stream.read(size)
        if not data: raise EOFError('Truncated stream frame')
        chunks.append(data); size-=len(data)
    return b''.join(chunks)

def mjpeg_frames(stream:BinaryIO)->Iterator[bytes]:
    """Parse Content-Length parts; never search inside image bytes for boundaries."""
    while True:
        line=stream.readline(8193)
        if not line: return
        if len(line)>8192: raise ValueError('Multipart line too long')
        if not line.strip(): continue
        if line.strip()==b'--robotcam--': return
        if line.strip()!=b'--robotcam': raise ValueError('Unexpected multipart boundary')
        length=None; total=0
        while True:
            line=stream.readline(8193); total+=len(line)
            if not line: raise EOFError('Truncated multipart headers')
            if total>8192: raise ValueError('Multipart headers too large')
            if line in (b'\r\n',b'\n'): break
            key,sep,value=line.partition(b':')
            if not sep: raise ValueError('Malformed multipart header')
            if key.lower()==b'content-length':
                if length is not None: raise ValueError('Duplicate Content-Length')
                length=int(value.strip())
        if length is None or not 4<=length<=MAX_FRAME: raise ValueError('Invalid frame length')
        yield _read_exact(stream,length)

class FrameOrder:
    def __init__(self): self.last:Metadata|None=None
    def accept(self,m:Metadata)->None:
        if self.last and self.last.boot_id==m.boot_id:
            if m.frame_id<=self.last.frame_id: raise ValueError('Duplicate or reordered frame')
            if m.dma_valid and self.last.dma_valid and m.dma_complete_us<=self.last.dma_complete_us:
                raise ValueError('Nonmonotonic capture timestamp')
        self.last=m

def camera_endpoint(base:str,path:str,stream:bool=False,*,port:int|None=None)->str:
    """Build a URL from a camera origin and optional service port."""
    parsed=urlsplit(base)
    if parsed.scheme!='http' or not parsed.hostname or parsed.username or parsed.password:
        raise ValueError('Expected an http://camera-host origin')
    if parsed.path not in ('','/') or parsed.query or parsed.fragment:
        raise ValueError('Camera URL must contain only scheme, host and optional port')
    host=parsed.hostname
    if ':' in host: host=f'[{host}]'
    port=81 if stream else port if port is not None else parsed.port
    authority=f'{host}:{port}' if port is not None else host
    return urlunsplit(('http',authority,path,'',''))

def save_frame(jpeg:bytes,directory:Path,order:FrameOrder)->Metadata:
    received_ns=time.monotonic_ns()  # Observe before parsing and disk I/O; not a kernel USB/network timestamp.
    m=jpeg_metadata(jpeg); order.accept(m); directory.mkdir(parents=True,exist_ok=True)
    stem=f'{m.boot_id:016x}-{m.frame_id:010d}'
    (directory/f'{stem}.jpg').write_bytes(jpeg)
    record=asdict(m); record['host_received_monotonic_ns']=received_ns
    record['timestamp_kind']='dma_complete_isr'
    record['clock_synchronized']=False; record['exposure_calibrated']=False
    (directory/f'{stem}.json').write_text(json.dumps(record,indent=2)+'\n')
    return m

def h264_chunks(stream: BinaryIO) -> Iterator[tuple[bytes, int]]:
    """Read the camera's direct HTTP stream, with one access unit per chunk."""
    while True:
        line = stream.readline(129)
        if not line:
            raise EOFError('H.264 connection ended before the final chunk')
        if len(line) > 128 or not line.endswith(b'\r\n'):
            raise ValueError('Malformed H.264 HTTP chunk header')
        size = int(line[:-2].split(b';', 1)[0], 16)
        if size == 0:
            return
        if not 0 < size <= MAX_FRAME:
            raise ValueError('Invalid H.264 access unit length')
        payload = _read_exact(stream, size)
        if _read_exact(stream, 2) != b'\r\n':
            raise ValueError('Malformed H.264 HTTP chunk terminator')
        yield payload, time.perf_counter_ns()


def write_h264_recording(stream: BinaryIO, directory: Path, frames: int, *,
                         on_first_frame: Callable[[Metadata], None] | None = None,
                         calibration: ExposureCalibration | None = None) -> dict:
    return write_h264_access_units(h264_chunks(stream), directory, frames, on_first_frame=on_first_frame,
                                   calibration=calibration)


def write_h264_access_units(access_units: Iterator[tuple[bytes, int]], directory: Path, frames: int, *,
                            on_first_frame: Callable[[Metadata], None] | None = None,
                            calibration: ExposureCalibration | None = None) -> dict:
    if frames < 1:
        raise ValueError('Frame count must be positive')
    directory.mkdir(parents=True, exist_ok=False)
    order = FrameOrder()
    count = missed = max_capture_interval_us = 0
    with (directory / 'video.h264').open('xb') as video, (directory / 'frames.jsonl').open('x', encoding='utf-8') as index:
        for payload, received_ns in access_units:
            units = [nal for nal in re.split(rb'\x00\x00\x00?\x01', payload) if nal]
            if not units:
                raise ValueError('Missing H.264 access unit')
            metadata = h264_sei_metadata(units[0])
            if not metadata.dma_valid:
                raise ValueError('Missing camera capture timestamp')
            if count == 0:
                if not {5, 7, 8}.issubset({nal[0] & 31 for nal in units}):
                    raise ValueError('Recording must start at a decodable H.264 keyframe')
                first, first_received_ns = metadata, received_ns
            else:
                if (metadata.boot_id, metadata.width, metadata.height) != (first.boot_id, first.width, first.height):
                    raise ValueError('Camera restarted or changed format during recording')
                missed += metadata.frame_id - order.last.frame_id - 1
                max_capture_interval_us = max(max_capture_interval_us,
                                              metadata.dma_complete_us - order.last.dma_complete_us)
            order.accept(metadata)
            record = {**asdict(metadata), 'offset': video.tell(), 'bytes': len(payload),
                      'host_received_perf_counter_ns': received_ns}
            if calibration is not None:
                record['estimated_exposure_mid_us'] = calibration.midpoint_us(metadata)
                record['exposure_row'] = calibration.row
            video.write(payload)
            index.write(json.dumps(record, separators=(',', ':')) + '\n')
            count += 1
            if count == 1 and on_first_frame is not None:
                on_first_frame(metadata)
            if count == frames:
                break
    if count < frames:
        raise EOFError(f'H.264 stream ended after {count} of {frames} frames')

    capture_span_us = metadata.dma_complete_us - first.dma_complete_us
    receive_span_ns = received_ns - first_received_ns
    result = {'frames': count, 'width': first.width, 'height': first.height,
              'boot_id': f'{first.boot_id:016x}', 'missed_frame_ids': missed,
              'max_capture_interval_us': max_capture_interval_us,
              'capture_fps': (count - 1) * 1e6 / capture_span_us if capture_span_us else None,
              'received_fps': (count - 1) * 1e9 / receive_span_ns if receive_span_ns else None}
    if calibration is not None:
        result['exposure_calibration'] = asdict(calibration)
    (directory / 'summary.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    return result


def record_h264(base: str, directory: Path, frames: int, *,
                on_first_frame: Callable[[Metadata], None] | None = None,
                calibration: ExposureCalibration | None = None) -> dict:
    # Use a direct connection to preserve the firmware's access unit boundaries.
    url = urlsplit(camera_endpoint(base, '/video.h264', stream=True))
    with socket.create_connection((url.hostname, url.port), timeout=5) as conn, conn.makefile('rb') as stream:
        conn.sendall(f'GET {url.path} HTTP/1.1\r\nHost: {url.netloc}\r\nConnection: close\r\n\r\n'.encode('ascii'))
        status = stream.readline(256)
        if not status.startswith(b'HTTP/1.1 200 '):
            raise ValueError(f'Could not open H.264 stream ({status.decode("ascii", errors="replace").strip()})')
        headers = parse_headers(stream)
        if headers.get_content_type() != 'video/h264' or headers.get('Transfer-Encoding', '').lower() != 'chunked':
            raise ValueError('Unexpected H.264 response format')
        return write_h264_recording(stream, directory, frames, on_first_frame=on_first_frame,
                                    calibration=calibration)


def estimate_clock(base:str,count:int=20)->dict:
    best=None
    for _ in range(count):
        t0=time.monotonic_ns()/1000
        with urlopen(camera_endpoint(base,'/clock'),timeout=3) as reply: r=json.load(reply)
        t3=time.monotonic_ns()/1000
        t1,t2=r['device_rx_us'],r['device_tx_us']
        network_rtt=(t3-t0)-(t2-t1)
        if network_rtt<0: continue
        sample={'boot_id':r['boot_id'],'device_minus_host_us':((t1-t0)+(t2-t3))/2,
                'network_round_trip_us':network_rtt,'assumption':'symmetric network delay',
                'accuracy_qualified':False,'ptp':False}
        if best is None or network_rtt<best['network_round_trip_us']: best=sample
    if best is None: raise RuntimeError('No valid clock samples')
    return best

def capture_audio(base: str, duration_ms: int = 1000) -> tuple[bytes, dict]:
    """Request a clip and verify the WAV and device read timestamps."""
    if not AUDIO_MIN_MS <= duration_ms <= AUDIO_MAX_MS:
        raise ValueError(f'Audio duration must be {AUDIO_MIN_MS}..{AUDIO_MAX_MS} ms')
    frames = duration_ms * AUDIO_RATE_HZ // 1000
    expected_size = 44 + frames * 2
    url = camera_endpoint(base, '/audio.wav', port=82) + f'?duration_ms={duration_ms}'
    with urlopen(url, timeout=duration_ms / 1000 + 5) as reply:
        if reply.headers.get_content_type() != 'audio/wav':
            raise ValueError('Expected an audio/wav response')
        data = reply.read(expected_size + 1)
        boot = reply.headers.get('X-Boot-Id', '')
        try:
            if len(boot) != 16 or any(c not in '0123456789abcdefABCDEF' for c in boot):
                raise ValueError('Invalid boot ID')
            start = int(reply.headers.get('X-Audio-Read-Start-Us', ''))
            end = int(reply.headers.get('X-Audio-Read-End-Us', ''))
            if start < 0 or end < start:
                raise ValueError('Invalid read time range')
        except ValueError as exc:
            raise ValueError('Invalid audio timing headers') from exc
    if len(data) != expected_size:
        raise ValueError('Unexpected WAV size')
    try:
        with wave.open(io.BytesIO(data), 'rb') as clip:
            if (clip.getnchannels(), clip.getsampwidth(), clip.getframerate(), clip.getnframes()) != (
                1, 2, AUDIO_RATE_HZ, frames
            ) or len(clip.readframes(frames)) != frames * 2:
                raise ValueError('Unexpected WAV format or frame count')
    except (wave.Error, EOFError) as exc:
        raise ValueError('Invalid PCM WAV') from exc
    return data, {
        'boot_id': boot,
        'audio_read_start_us': start,
        'audio_read_end_us': end,
        'sample_rate_hz': AUDIO_RATE_HZ,
        'sample_count': frames,
    }

def load_playback_pcm(path: Path) -> bytes:
    """Load at most five seconds of signed 16-bit little-endian mono PCM."""
    try:
        with wave.open(str(path), 'rb') as clip:
            if (clip.getnchannels(), clip.getsampwidth(), clip.getframerate()) != (1, 2, AUDIO_RATE_HZ):
                raise ValueError('Playback needs a 16 kHz, 16-bit mono PCM WAV')
            frames = clip.getnframes()
            if not 1 <= frames <= MAX_AUDIO_FRAMES:
                raise ValueError('Playback WAV must contain up to five seconds of audio')
            pcm = clip.readframes(frames)
    except (wave.Error, EOFError) as exc:
        raise ValueError('Invalid PCM WAV') from exc
    if len(pcm) != frames * 2:
        raise ValueError('Truncated playback WAV')
    return pcm

def tone_pcm(frequency_hz: float, duration_ms: int = 300) -> bytes:
    if not 100 <= frequency_hz <= 4000:
        raise ValueError('Tone frequency must be 100..4000 Hz')
    if not AUDIO_MIN_MS <= duration_ms <= AUDIO_MAX_MS:
        raise ValueError(f'Tone duration must be {AUDIO_MIN_MS}..{AUDIO_MAX_MS} ms')
    frames = duration_ms * AUDIO_RATE_HZ // 1000
    step = math.tau * frequency_hz / AUDIO_RATE_HZ
    return struct.pack(f'<{frames}h', *(round(32767 * math.sin(step * i)) for i in range(frames)))

def play_audio(base: str, pcm: bytes, volume: int = 50) -> dict:
    """Upload canonical PCM WAV and wait for the board to drain playback."""
    frames = len(pcm) // 2
    if len(pcm) % 2 or not 1 <= frames <= MAX_AUDIO_FRAMES:
        raise ValueError('Playback requires up to five seconds of complete 16-bit PCM samples')
    if not 0 <= volume <= 100:
        raise ValueError('Volume must be 0..100 percent')
    if volume != 100:
        pcm = struct.pack(f'<{frames}h', *(int(sample * volume / 100)
                                          for (sample,) in struct.iter_unpack('<h', pcm)))
    output = io.BytesIO()
    with wave.open(output, 'wb') as clip:
        clip.setparams((1, 2, AUDIO_RATE_HZ, frames, 'NONE', 'not compressed'))
        clip.writeframes(pcm)
    request = Request(camera_endpoint(base, '/speaker.wav', port=82), data=output.getvalue(),
                      headers={'Content-Type': 'audio/wav'}, method='POST')
    with urlopen(request, timeout=frames / AUDIO_RATE_HZ + 5) as reply:
        data = reply.read(513)
    if len(data) > 512:
        raise ValueError('Oversized playback response')
    result = json.loads(data)
    if not isinstance(result, dict) or result.get('samples_played') != frames or (
        result.get('sample_rate_hz') != AUDIO_RATE_HZ
    ):
        raise ValueError('Invalid playback acknowledgement')
    return result

def main()->None:
    p=argparse.ArgumentParser(description=__doc__)
    sub=p.add_subparsers(dest='command',required=True)
    for command in ('snapshot','stream','clock'):
        s=sub.add_parser(command); s.add_argument('url',help='http://camera-ip')
        if command!='clock': s.add_argument('--output',type=Path,default=Path('captures'))
        if command=='snapshot': s.add_argument('--guard-ms',type=int,default=100)
        if command=='stream': s.add_argument('--frames',type=int,default=30)
    record = sub.add_parser('record', help='save an H.264 recording and per-frame timestamps')
    record.add_argument('url', help='http://camera-ip')
    record.add_argument('--frames', type=int, default=900)
    record.add_argument('--output', type=Path, required=True, help='new recording directory')
    record.add_argument('--calibration', type=Path, help='LED calibration report for this camera and fixed exposure')
    usb=sub.add_parser('usb'); usb.add_argument('--device',default='/dev/video0')
    usb.add_argument('--output',type=Path,default=Path('captures')); usb.add_argument('--frames',type=int,default=30)
    audio = sub.add_parser('audio', help='record a short WAV from the onboard microphone')
    audio.add_argument('url', help='http://camera-ip')
    audio.add_argument('--duration-ms', type=int, default=1000)
    audio.add_argument('--output', type=Path, required=True, help='new WAV file')
    play = sub.add_parser('play', help='play a tone or WAV through the board speaker')
    play.add_argument('url', help='http://camera-ip')
    source = play.add_mutually_exclusive_group(required=True)
    source.add_argument('--wav', type=Path, help='16 kHz, 16-bit mono PCM WAV, up to 5 s')
    source.add_argument('--tone-hz', type=float, help='generate a sine tone from 100 to 4000 Hz')
    play.add_argument('--duration-ms', type=int, help='tone duration in milliseconds, default 300')
    play.add_argument('--volume', type=int, default=50, help='PCM level from 0 to 100 percent, default 50')
    a=p.parse_args(); order=FrameOrder()
    if hasattr(a,'frames') and a.frames<1: p.error('frames must be positive')
    if a.command=='clock': print(json.dumps(estimate_clock(a.url),indent=2)); return
    if a.command == 'record':
        try:
            calibration = ExposureCalibration.load(a.calibration) if a.calibration else None
            print(json.dumps(record_h264(a.url, a.output, a.frames, calibration=calibration), indent=2))
        except (OSError, EOFError, ValueError) as exc:
            p.error(str(exc))
        return
    if a.command == 'play':
        try:
            if a.wav is not None:
                if a.duration_ms is not None:
                    p.error('--duration-ms applies to generated tones')
                pcm = load_playback_pcm(a.wav)
            else:
                pcm = tone_pcm(a.tone_hz, 300 if a.duration_ms is None else a.duration_ms)
            print(json.dumps(play_audio(a.url, pcm, a.volume)))
        except HTTPError as exc:
            if exc.code == 403:
                p.error('Speaker disarmed. Send speaker on at the board’s USB-C serial console.')
            p.error(f'Camera playback request failed with HTTP {exc.code}')
        except (OSError, ValueError) as exc:
            p.error(str(exc))
        return
    if a.command == 'audio':
        try:
            if a.output.exists():
                raise FileExistsError(f'Choose a new output file. {a.output} already exists.')
            data, metadata = capture_audio(a.url, a.duration_ms)
            a.output.parent.mkdir(parents=True, exist_ok=True)
            with a.output.open('xb') as wav:
                wav.write(data)
        except HTTPError as exc:
            if exc.code == 403:
                p.error('Microphone disarmed. Send mic on at the board’s USB-C serial console.')
            p.error(f'Camera audio request failed with HTTP {exc.code}')
        except (OSError, ValueError) as exc:
            p.error(str(exc))
        print(json.dumps({'file': str(a.output), **metadata}))
        return
    if a.command=='snapshot':
        if not 0<=a.guard_ms<=2000: p.error('guard-ms must be 0..2000')
        with urlopen(camera_endpoint(a.url,'/snapshot')+f'?guard_ms={a.guard_ms}',timeout=5) as r:
            jpeg=r.read(MAX_FRAME+1)
        if len(jpeg)>MAX_FRAME: raise ValueError('Oversized snapshot')
        print(json.dumps(asdict(save_frame(jpeg,a.output,order)))); return
    if a.command=='stream':
        with urlopen(camera_endpoint(a.url,'/stream',stream=True),timeout=5) as r:
            for i,jpeg in enumerate(mjpeg_frames(r),1):
                print(json.dumps(asdict(save_frame(jpeg,a.output,order))))
                if i>=a.frames: break
        return
    if a.command=='usb':
        try: import av
        except ImportError: p.error('USB raw capture needs PyAV: pip install av (Linux V4L2)')
        with av.open(a.device,format='v4l2',options={'input_format':'mjpeg','video_size':'1920x1080','framerate':'30'}) as device:
            count=0
            for packet in device.demux(video=0):
                jpeg=bytes(packet)
                if not jpeg: continue
                print(json.dumps(asdict(save_frame(jpeg,a.output,order))))
                count+=1
                if count>=a.frames: break

if __name__=='__main__': main()
