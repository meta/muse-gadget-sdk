#!/usr/bin/env python3
"""Verify the delivered core artifact excludes media and unsafe diagnostic CLI."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess


def validate_sources(root, lock):
    """Check actual dependency bytes, not only a self-reported manifest."""
    for entry in lock['files']:
        source = root / entry['path']
        if not source.is_file() or hashlib.sha256(source.read_bytes()).hexdigest() != entry['sha256']:
            raise RuntimeError('Pinned official source mismatch: '+entry['path'])
    license_file = root / 'LICENSE'
    if not license_file.is_file() or hashlib.sha256(license_file.read_bytes()).hexdigest() != lock['license_sha256']:
        raise RuntimeError('Pinned official LICENSE mismatch')


def validate_rf(directory, commands):
    main = [row for row in commands if Path(row['file']).name == 'main.c']
    if len(main) != 1:
        raise RuntimeError('Expected exactly one application main.c')
    flags = main[0].get('command', ' '.join(main[0].get('arguments', [])))
    application_dual = '-DCONFIG_MUSE_STANDALONE_DUAL_ANT=1' in flags
    config = (directory / 'generated/autoconfig.def').read_text()
    if not re.search(r'^CONFIG_SYSINIT=y$', config, re.M):
        raise RuntimeError('SDK SYSINIT must own platform startup')
    if re.search(r'^CONFIG_CHIP="bl618dg"$', config, re.M):
        topology = 'STANDALONE_DUAL_ANT' if application_dual else 'COMBO'
        if not re.search(r'^CONFIG_COEX_BOARD_TOPOLOGY_' + topology + r'=y$', config, re.M):
            raise RuntimeError('SDK/application RF topology mismatch')
        if application_dual and not re.search(r'^CONFIG_COEX_DUAL_ANT_EXPERIMENTAL=y$', config, re.M):
            raise RuntimeError('SDK dual-antenna board approval is missing')
    elif application_dual:
        raise RuntimeError('Dual-antenna mode requires BL618DG')
    return 'standalone_dual_ant' if application_dual else 'combo_2.4GHz'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, default=Path('build'))
    parser.add_argument('--chip', choices=('bl618dg', 'bl616cl'),
                        help='Target chip used for the build')
    parser.add_argument('--app-limit', type=int, default=2 * 1024 * 1024,
                        help='Actual application slot size in bytes (default: this board 2 MiB)')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    directory = args.build_dir
    config = (directory / 'generated/autoconfig.def').read_text()
    for name in ('CONFIG_BSP_AUDIO_CODEC', 'CONFIG_BSP_AUDIO_PLAYER', 'CONFIG_TJPGDEC',
                 'CONFIG_MULTIMEDIA', 'CONFIG_MUSE_DEVELOPMENT_DIAGNOSTICS'):
        if re.search(r'^'+name+r'=y$', config, re.M):
            raise RuntimeError('Delivery profile must disable '+name)
    commands = json.loads((directory / 'compile_commands.json').read_text())
    excluded = {'muse_display.c', 'muse_audio.c', 'muse_voice.cpp', 'muse_input.c',
                'muse_chat.cpp', 'muse_voice_wav.c', 'muse_resample.c',
                'muse_media.c', 'muse_media_commands.c',
                'muse_tts.c', 'wave_player.c', 'builtin_audio.c', 'minimp3.c',
                'muse_font_cjk.c', 'ek79007_wks70wsv114_dsi.c'}
    unexpected = sorted({Path(row['file']).name for row in commands} & excluded)
    if unexpected:
        raise RuntimeError('Media sources compiled into core: '+', '.join(unexpected))
    rf_mode = validate_rf(directory, commands)
    cache = (directory / 'CMakeCache.txt').read_text()
    source_root = re.search(r'^MUSE_SDK_ROOT:[^=]+=(.+)$', cache, re.M)
    if not source_root:
        raise RuntimeError('Cannot locate MUSE_SDK_ROOT in build cache')
    lock = json.loads((Path(__file__).resolve().parents[1] / 'MUSE_NOISE_CORE_LOCK.json').read_text())
    validate_sources(Path(source_root[1]), lock)
    out = directory / 'build_out'
    # BL618DG uses the AP suffix; single-core BL616CL artifacts do not.
    images = list(out.glob('muse_gadget_*.bin'))
    executables = list(out.glob('muse_gadget_*.elf'))
    if len(images)!=1 or len(executables)!=1:
        raise RuntimeError('Expected one core application BIN and ELF')
    image = images[0].read_bytes()
    if not 0 < len(image) <= args.app_limit:
        raise RuntimeError('Application BIN exceeds its configured slot')
    for name in ('muse_screen', 'muse_audio', 'muse_voice', 'muse_bench', 'muse_json',
                 'muse_confirm', 'muse_tls_probe', 'muse_time', 'muse_test'):
        if name.encode()+b'\0' in image:
            raise RuntimeError('Excluded CLI present in BIN: '+name)
    cache = (directory / 'CMakeCache.txt').read_text()
    match = re.search(r'^CMAKE_NM:FILEPATH=(.+)$', cache, re.M)
    if not match:
        raise RuntimeError('Cannot locate the toolchain nm')
    symbols = subprocess.check_output([match[1], '-C', str(executables[0])], text=True)
    if re.search(r'\bmuse_(?:display|audio|voice|tts|input)_', symbols):
        raise RuntimeError('Media implementation symbols found in core ELF')
    chip = args.chip or ('bl618dg' if '_bl618dg_' in images[0].name else 'bl616cl')
    expected_chip = 'bl618dg' if '_bl618dg_' in images[0].name else 'bl616cl'
    if chip != expected_chip:
        raise RuntimeError('Artifact name does not match --chip')
    result = {'result':'PASS', 'chip':chip, 'bytes':len(image), 'app_limit':args.app_limit,
              'remaining_bytes':args.app_limit-len(image),
              'sha256':hashlib.sha256(image).hexdigest(),
              'official_revision':lock['revision'], 'official_sources_verified':True,
              'rf_mode':rf_mode, 'rf_modes_match':True,
              'compiled_media_sources':unexpected, 'excluded_cli_absent':True,
              'media_symbols_absent':True}
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps(result))


if __name__ == '__main__':
    main()
