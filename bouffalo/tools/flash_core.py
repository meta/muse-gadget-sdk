#!/usr/bin/env python3
"""Validate and flash the generated core image using Bouffalo's UART loader.

Does not mass erase. Uses the generated boot2/partition/application region config
and the loader's verification/reset. Stop other serial monitors before running.
"""
import argparse
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-root', type=Path, required=True)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--chip', choices=('bl618dg', 'bl616cl'), required=True)
    parser.add_argument('--port', required=True)
    parser.add_argument('--baud', type=int, default=2000000)
    parser.add_argument('--log', type=Path, required=True)
    args = parser.parse_args()
    sdk, build = args.sdk_root.resolve(), args.build_dir.resolve()
    subprocess.run([sys.executable, str(ROOT/'tools/check_core_dependencies.py'),
                    '--sdk-root', str(sdk)], check=True)
    subprocess.run([sys.executable, str(ROOT/'tools/validate_core_build.py'),
                    '--build-dir', str(build), '--chip', args.chip], check=True)
    # INI paths are interpreted by the loader relative to its config file.
    config = build/'flash_prog_cfg.ini'
    if not config.is_file():
        parser.error('Missing generated flash_prog_cfg.ini')
    loader = sdk/'tools/bflb_tools/bouffalo_flash_cube/BLFlashCommand-ubuntu'
    if not loader.is_file():
        parser.error('Linux Bouffalo UART loader is missing')
    args.log.parent.mkdir(parents=True, exist_ok=True)
    loader_args = [str(loader), '--interface=uart', '--baudrate='+str(args.baud),
                   '--port='+args.port, '--chipname='+args.chip]
    if args.chip == 'bl618dg':
        loader_args.append('--cpu_id=ap')
    loader_args.extend(['--config='+str(config), '--reset'])
    with args.log.open('w') as output:
        args.log.chmod(0o600)
        result = subprocess.run(loader_args, cwd=ROOT,
                                stdout=output, stderr=subprocess.STDOUT)
    if result.returncode:
        raise SystemExit('Flash failed; inspect '+str(args.log))
    print('Flash verified and reset completed. Log: '+str(args.log))


if __name__ == '__main__':
    main()
