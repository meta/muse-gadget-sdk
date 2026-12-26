#!/usr/bin/env python3
"""Verify optional media artifacts, dependency bytes and feature isolation."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess

from validate_core_build import validate_rf, validate_sources

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    directory = args.build_dir
    config = (directory / 'generated/autoconfig.def').read_text()
    enabled = lambda name: bool(re.search(r'^CONFIG_' + name + r'=y$', config, re.M))
    if not enabled('MUSE_MEDIA'):
        raise RuntimeError('Use validate_core_build.py for core firmware')
    commands = json.loads((directory / 'compile_commands.json').read_text())
    names = {Path(row['file']).name for row in commands}
    required = {'muse_media.c', 'muse_media_commands.c', 'muse_audio.c',
                'muse_display.c', 'muse_chat.cpp', 'muse_voice_wav.c', 'muse_input.c',
                'minimp3.c'}
    chip = 'bl616cl' if re.search(r'^CONFIG_CHIP="bl616cl"$', config, re.M) else 'bl618dg'
    if chip == 'bl616cl':
        required |= {'board_bl616cl_ave_v10.c', 'st7796_dbi.c', 'bl_mipi_dbi.c'}
        excluded = {'board_bl618dgdk.c', 'board_bl618dgdk_gpio.c',
                    'ek79007_wks70wsv114_dsi.c', 'mipi_dsi_v2.c'}
    else:
        required |= {'board_bl618dgdk.c', 'board_bl618dgdk_gpio.c'}
        excluded = {'board_bl616cl_ave_v10.c', 'st7796_dbi.c', 'bl_mipi_dbi.c'}
    if excluded & names:
        raise RuntimeError('Wrong board backend: ' + str(sorted(excluded & names)))
    if required - names:
        raise RuntimeError('Missing media sources: ' + str(sorted(required - names)))
    for feature, sources in (
        ('MUSE_LOCAL_TTS', {'muse_tts.c'}),
    ):
        if (enabled(feature) and not sources <= names) or (not enabled(feature) and sources & names):
            raise RuntimeError('Feature/source mismatch: ' + feature)
    cache = (directory / 'CMakeCache.txt').read_text()
    def cached(name):
        match = re.search(r'^' + name + r':[^=]+=(.+)$', cache, re.M)
        if not match:
            raise RuntimeError('Missing cache dependency: ' + name)
        return Path(match[1])
    lock = json.loads((ROOT / 'MUSE_NOISE_CORE_LOCK.json').read_text())
    validate_sources(cached('MUSE_SDK_ROOT'), lock)
    decoder = json.loads((ROOT / 'MINIMP3_LOCAL_LOCK.json').read_text())
    decoder_root = cached('MUSE_MINIMP3_ROOT')
    for entry in decoder['files']:
        if hashlib.sha256((decoder_root / entry['path']).read_bytes()).hexdigest() != entry['sha256']:
            raise RuntimeError('MP3 dependency mismatch: ' + entry['path'])
    images = list((directory / 'build_out').glob('muse_gadget_*.bin'))
    if len(images) != 1:
        raise RuntimeError('Expected exactly one application BIN')
    image = images[0].read_bytes()
    limit = 2 * 1024 * 1024
    if not 0 < len(image) <= limit:
        raise RuntimeError('Application exceeds the 2 MiB application slot')
    executables = list((directory / 'build_out').glob('muse_gadget_*.elf'))
    if len(executables) != 1:
        raise RuntimeError('Expected exactly one ELF')
    symbols = subprocess.check_output([str(cached('CMAKE_NM')), '-C', str(executables[0])], text=True)
    addresses = {name: int(address, 16) for address, name in
                 re.findall(r'^([0-9a-fA-F]+)\s+\w\s+(.+)$', symbols, re.M)}
    psram_start = addresses.get('__psram_noinit_data_start__',
                                addresses.get('__psram_noinit_start__'))
    psram_end = addresses.get('__psram_noinit_data_end__',
                              addresses.get('__psram_noinit_end__'))
    if psram_start is None or psram_end is None:
        raise RuntimeError('Missing PSRAM noinit section bounds')
    for name in ('rx_buf', 'att_rx_buf', 'saved', 'ack_json', 'reply'):
        if not psram_start <= addresses.get(name, 0) < psram_end:
            raise RuntimeError('Application buffer is outside PSRAM: ' + name)
    for name in ('screen_cli', 'audio_cli', 'voice_cli'):
        present = bool(re.search(r'\b' + name + r'$', symbols, re.M))
        if present:
            raise RuntimeError('Diagnostic CLI gate mismatch: ' + name)
    if bool(re.search(r'\btts_config_cli$', symbols, re.M)) != enabled('MUSE_LOCAL_TTS'):
        raise RuntimeError('TTS configuration CLI gate mismatch')
    result = {'result': 'PASS', 'chip': chip, 'bytes': len(image), 'app_limit': limit,
              'remaining_bytes': limit - len(image),
              'sha256': hashlib.sha256(image).hexdigest(),
              'tts': enabled('MUSE_LOCAL_TTS'),
              'rf_mode': validate_rf(directory, commands),
              'official_sources_verified': True, 'decoder_sources_verified': True,
              'feature_sources_match': True, 'diagnostic_cli_matches': True,
              'application_buffers_in_psram': True}
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
