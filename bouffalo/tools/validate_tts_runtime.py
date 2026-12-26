#!/usr/bin/env python3
"""Silent board TTS cycles and service failure/recovery; no microphone use."""
import argparse
import base64
import json
from pathlib import Path
import re
import subprocess
import sys
import time

from project_paths import ROOT


class Board:
    def __init__(self, port, baud):
        import serial
        self.s = serial.Serial()
        self.s.port = port; self.s.baudrate = baud; self.s.timeout = .1
        self.s.write_timeout = 2; self.s.dtr = False; self.s.rts = False; self.s.exclusive = True
        self.s.open(); self.pending = b''

    def close(self): self.s.close()

    def send(self, text):
        for byte in ('\r\n' + text + '\r\n').encode():
            self.s.write(bytes([byte])); time.sleep(.008)

    def wait(self, pattern, seconds=10):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.pending += self.s.read(4096)
            while b'\n' in self.pending:
                row, self.pending = self.pending.split(b'\n', 1)
                row = row.decode(errors='replace')
                if any(x in row for x in ('MALLOC_FAILED', 'exception_entry', 'MUSE ASSERT', 'Stack overflow')):
                    raise RuntimeError('board reported an exception')
                match = re.search(pattern, row)
                if match: return match
        raise TimeoutError('expected board marker not received: ' + pattern)

    def result(self, command, kind):
        self.send(command)
        return json.loads(self.wait('MUSE ' + kind + r'_RESULT (\{.*\})').group(1))

    def volume(self, value):
        result = self.result('muse_audio volume ' + str(value), 'AUDIO')
        assert result['ok'] and result['payload']['volume'] == value

    def status(self):
        self.send('muse_status')
        m = self.wait(r'MUSE STATUS .*wifi=(\d).*heap=(\d+).*cloud=(\d).*ocram=(\d+).*psram=(\d+)')
        return dict(zip(('wifi', 'heap', 'cloud', 'ocram', 'psram'), map(int, m.groups())))

    def say(self, expect_ok=True):
        start = time.monotonic()
        text = base64.b64encode('\u4f60\u597d\u3002'.encode()).decode()
        result = self.result('muse_voice say_b64 ' + text, 'VOICE')
        assert result['ok']
        m = self.wait(r'MUSE TTS_DONE ok=(\d) samples=(\d+) error=([^\s]+)', 90)
        assert bool(int(m[1])) == expect_ok, 'unexpected TTS result'
        if expect_ok: assert int(m[2]) > 0 and m[3] == 'none'
        return {'ok':bool(int(m[1])), 'samples':int(m[2]), 'error':m[3],
                'elapsed_seconds':round(time.monotonic() - start, 3)}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--serial', default='/dev/ttyACM0')
    p.add_argument('--baudrate', type=int, default=2000000)
    p.add_argument('--cycles', type=int, default=10)
    p.add_argument('--service-config', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    args = p.parse_args()
    if not 1 <= args.cycles <= 100: p.error('--cycles must be 1-100')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    records = {'cycles':[], 'result':'RUNNING'}
    def save(): args.output.write_text(json.dumps(records, indent=2) + '\n')
    def service(action):
        process = subprocess.run([sys.executable, str(ROOT / 'tools/tts_service.py'), action,
            '--config', str(args.service_config.resolve())], capture_output=True, text=True, timeout=90)
        if process.returncode: raise RuntimeError('service ' + action + ' failed; inspect manager logs')
    board = None; original_volume = None
    try:
        service('check')
        board = Board(args.serial, args.baudrate)
        state = board.result('muse_voice status', 'VOICE')['payload']
        if state.get('tts', {}).get('busy'): raise RuntimeError('TTS is busy; retry when idle')
        audio = board.result('muse_audio', 'AUDIO')['payload']
        if audio.get('recording') or audio.get('playing'): raise RuntimeError('audio is busy')
        original_volume = audio['volume']; board.volume(0)
        records['baseline'] = board.status(); save()
        for index in range(args.cycles):
            result = board.say(); result.update(board.status())
            assert result['wifi'] == result['cloud'] == 1
            records['cycles'].append(result); save()
            print(json.dumps({'event':'cycle', 'index':index+1, **result}), flush=True)
        board.close(); board = None
        try:
            service('stop')
            board = Board(args.serial, args.baudrate)
            records['service_unavailable'] = board.say(expect_ok=False)
            records['offline_service_board_status'] = board.status()
            assert records['offline_service_board_status']['wifi'] == records['offline_service_board_status']['cloud'] == 1
            board.close(); board = None
        finally:
            if board:
                board.close(); board = None
            service('start')
        board = Board(args.serial, args.baudrate)
        records['recovery'] = board.say(); records['final'] = board.status()
        tts = board.result('muse_voice status', 'VOICE')['payload']['tts']
        assert not tts['busy'] and not tts['last_error'] and tts['automatic']
        records['tts_status'] = tts
        records['result'] = 'PASS'
    except Exception as e:
        records.update(result='FAIL', error=type(e).__name__ + ': ' + str(e))
        raise
    finally:
        try:
            if original_volume is not None:
                if board is None: board = Board(args.serial, args.baudrate)
                board.volume(original_volume)
                records['volume_restored'] = original_volume
        finally:
            if board: board.close()
            save()
    print(json.dumps({'result':records['result'], 'cycles':len(records['cycles']),
                      'volume_restored':records['volume_restored']}), flush=True)


if __name__ == '__main__':
    main()
