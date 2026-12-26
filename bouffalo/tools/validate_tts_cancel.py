#!/usr/bin/env python3
"""Silent real-board cancellation and recovery, without microphone capture."""
import argparse
import base64
import json
from pathlib import Path
import time

from validate_tts_runtime import Board


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--serial', default='/dev/ttyACM0')
    p.add_argument('--baudrate', type=int, default=2000000)
    p.add_argument('--output', type=Path, required=True)
    args = p.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    result = {'result':'RUNNING'}; original_volume = None
    board = Board(args.serial, args.baudrate)

    def voice(): return board.result('muse_voice status', 'VOICE')['payload']

    def queue():
        text = base64.b64encode('\u4f60\u597d\uff0c\u8bf7\u653e\u677e\u5fc3\u60c5\uff0c\u4fdd\u6301\u8f7b\u677e\u3002'.encode()).decode()
        reply = board.result('muse_voice say_b64 ' + text, 'VOICE')
        assert reply['ok'], 'TTS did not accept the job'

    def until(predicate, timeout=90):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            state = voice()
            if predicate(state): return state
            time.sleep(.15)
        raise TimeoutError('voice state did not reach the expected phase')

    def cancel():
        start = time.monotonic()
        reply = board.result('muse_voice cancel', 'VOICE'); assert reply['ok']
        state = until(lambda s: not s['busy'] and not s['tts']['busy'], 10)
        assert state['tts']['phase'] == 'cancelled'
        audio = board.result('muse_audio', 'AUDIO')['payload']
        assert not audio['playing'] and not audio['recording']
        status = board.status(); assert status['wifi'] == status['cloud'] == 1
        return {'elapsed_seconds':round(time.monotonic()-start, 3),
                'tts':state['tts'], 'device':status}

    try:
        state = voice(); assert not state['busy'] and not state['tts']['busy']
        audio = board.result('muse_audio', 'AUDIO')['payload']
        assert not audio['playing'] and not audio['recording']
        original_volume = audio['volume']; board.volume(0)
        result['baseline'] = board.status()
        queue()
        until(lambda s: s['tts']['phase'] == 'synthesizing', 10)
        result['cancel_synthesis'] = cancel()
        print('PASS: cancel while synthesizing', flush=True)
        result['recovery_after_synthesis_cancel'] = board.say()
        queue()
        until(lambda s: s['tts']['phase'] == 'speaking')
        result['cancel_playback'] = cancel()
        print('PASS: cancel while playing', flush=True)
        result['recovery_after_playback_cancel'] = board.say()
        result['final'] = board.status(); result['result'] = 'PASS'
    except Exception as e:
        result.update(result='FAIL', error=type(e).__name__ + ': ' + str(e))
        raise
    finally:
        try:
            if original_volume is not None:
                # Ensure an interrupted test does not leave queued playback.
                board.result('muse_voice cancel', 'VOICE')
                until(lambda s: not s['busy'] and not s['tts']['busy'], 10)
                board.volume(original_volume); result['volume_restored'] = original_volume
        finally:
            board.close()
            args.output.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result), flush=True)


if __name__ == '__main__':
    main()
