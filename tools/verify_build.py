"""Check resolved build settings and the linked CSI timestamp hook, without hardware."""
import argparse
import json
from pathlib import Path
import subprocess


def verify(build: Path, usb: bool = False) -> dict:
    build = build.resolve()
    desc = json.loads((build / 'project_description.json').read_text())
    config = json.loads((build / 'config' / 'sdkconfig.json').read_text())
    expected = {
        'IDF_TARGET': 'esp32p4',
        'CAMERA_OV5647_MIPI_IF_FORMAT_INDEX_DEFAULT': 3,
        'CAMERA_OV5647_MIPI_RAW10_1920X1080_30FPS': True,
        'UVC_CAM1_FRAMESIZE_WIDTH': 1920,
        'UVC_CAM1_FRAMESIZE_HEIGT': 1080,
        'UVC_CAM1_FRAMERATE': 30,
        'FRAMESIZE_FHD': True,
        'UVC_MODE_BULK_CAM1': True,
        'TINYUSB_RHPORT_HS': True,
        'PARTITION_TABLE_CUSTOM': True,
        'SPIRAM': True,
        'ROBOTCAM_USB_POWER_REWORKED': usb,
    }
    for name, value in expected.items():
        if config.get(name, False) != value:
            raise ValueError(f'{name}: expected {value}, got {config.get(name)}')
    if usb and config['ROBOTCAM_USB_VBUS_GPIO'] < 0:
        raise ValueError('USB compile check has no host VBUS GPIO')
    if not usb and (config['ROBOTCAM_USB_VBUS_GPIO'] != -1 or config['ROBOTCAM_DEFAULT_MODE'] != 0):
        raise ValueError('Stock package must keep USB inhibited and boot in auto/Ethernet')
    compiler = Path(desc['c_compiler'])
    suffix = compiler.suffix
    prefix = compiler.name.removesuffix('gcc' + suffix)
    nm = compiler.with_name(prefix + 'nm' + suffix)
    objdump = compiler.with_name(prefix + 'objdump' + suffix)
    elf = build / desc['app_elf']
    symbols = subprocess.check_output([str(nm), '--defined-only', str(elf)], text=True)
    if not any(line.split()[1:] == ['T', 'robotcam_on_capture_done'] for line in symbols.splitlines()):
        raise ValueError('Strong application capture hook is not linked')
    assembly = subprocess.check_output([
        str(objdump), '-d', '--disassemble=esp_video_device_common_on_trans_finished', str(elf)
    ], text=True)
    if '<robotcam_on_capture_done>' not in assembly:
        raise ValueError('CSI completion callback does not call the application hook')
    result = {
        'target': desc['target'], 'version': desc['project_version'],
        'silicon_min_revision': config['ESP32P4_REV_MIN_FULL'],
        'silicon_max_revision': config['ESP32P4_REV_MAX_FULL'],
        'usb_compile_check': usb, 'strong_hook_linked_and_called': True,
        'application_bytes': (build / desc['app_bin']).stat().st_size,
        'hardware_tested': False,
    }
    (build / 'verified-build.json').write_text(json.dumps(result, indent=2) + '\n')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('--usb-compile-check', action='store_true')
    args = parser.parse_args()
    print(json.dumps(verify(args.build, args.usb_compile_check), indent=2))
