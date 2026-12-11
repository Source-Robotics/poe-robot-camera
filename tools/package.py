"""Create a local stock-power bench ZIP; never flash or publish anything."""
import argparse
from datetime import datetime, timezone
import hashlib
import io
import json
from pathlib import Path
import subprocess
import zipfile

from verify_build import verify

ROOT = Path(__file__).resolve().parents[1]


def git(*args: str) -> bytes:
    return subprocess.check_output([
        'git', '-c', f'safe.directory={ROOT.as_posix()}', '-C', str(ROOT), *args
    ])


def package(build: Path) -> Path:
    checks = verify(build)
    if git('status', '--porcelain', '--untracked-files=normal').strip():
        raise ValueError('Commit the project source before packaging')
    commit = git('rev-parse', 'HEAD').decode().strip()
    family = 'p4-pre3' if checks['silicon_max_revision'] < 300 else 'p4-rev3'
    name = f'robotcam-0.1.0-{family}-{commit[:8]}-bench'
    build = build.resolve()
    flash = json.loads((build / 'flasher_args.json').read_text())
    source = git('archive', '--format=zip', 'HEAD')
    entries = {'source.zip': source}
    for offset, relative in flash['flash_files'].items():
        entries[relative] = (build / relative).read_bytes()
    for filename in ('flash_args', 'flasher_args.json', 'verified-build.json'):
        entries[filename] = (build / filename).read_bytes()
    desc = json.loads((build / 'project_description.json').read_text())
    entries['sdkconfig'] = Path(desc['config_file']).read_bytes()
    entries['dependencies.lock'] = (ROOT / 'dependencies.lock').read_bytes()
    entries['README.txt'] = (
        f'LOCAL BENCH IMAGE - HARDWARE UNTESTED\nSource commit: {commit}\n'
        f'Chip revision range: {checks["silicon_min_revision"]}..{checks["silicon_max_revision"]} '
        '(major*100 + minor). Match the actual chip before flashing.\n'
        'Default: Ethernet MJPEG over PoE; stock USB-A device mode inhibited.\n'
        'No USB power rework, exposure calibration or PTP qualification is implied.\n'
        'Extract this ZIP, open an ESP-IDF v5.5.3 terminal in the extracted folder, then:\n'
        '  python -m esptool --chip esp32p4 --port COM7 chip_id\n'
        'After confirming the chip revision matches this package, to program via USB-C:\n'
        '  python -m esptool --chip esp32p4 --port COM7 write_flash "@flash_args"\n'
        'Replace COM7 with the actual port. Read source.zip/docs/bench.md and hardware.md first.\n'
        'This does not erase NVS. An earlier persisted mode can override the default; '
        'send "mode auto" through the programming UART when needed.\n'
    ).encode()
    manifest = {
        'created_utc': datetime.now(timezone.utc).isoformat(),
        'source_commit': commit, 'sdk': 'ESP-IDF v5.5.3',
        'sdk_commit': '2c211b236707889e8400c4dc5644dd5c4ee071e0',
        'checks': checks, 'flash_settings': flash['flash_settings'],
        'flash_files': flash['flash_files'],
        'files': {name: {'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest()}
                  for name, data in entries.items()},
    }
    entries['manifest.json'] = (json.dumps(manifest, indent=2) + '\n').encode()
    destination = ROOT / 'dist' / (name + '.zip')
    destination.parent.mkdir(exist_ok=True)
    with zipfile.ZipFile(destination, 'w', zipfile.ZIP_DEFLATED) as archive:
        for relative, data in entries.items():
            archive.writestr(relative, data)
    # Verify the serialized artifact, including the nested source archive.
    with zipfile.ZipFile(destination) as archive:
        assert archive.testzip() is None
        for relative, record in manifest['files'].items():
            data = archive.read(relative)
            assert len(data) == record['bytes']
            assert hashlib.sha256(data).hexdigest() == record['sha256']
        with zipfile.ZipFile(io.BytesIO(archive.read('source.zip'))) as sources:
            assert sources.testzip() is None and 'main/camera.c' in sources.namelist()
    print(json.dumps({'package': str(destination), 'bytes': destination.stat().st_size,
                      'sha256': hashlib.sha256(destination.read_bytes()).hexdigest()}, indent=2))
    return destination


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    package(parser.parse_args().build)
