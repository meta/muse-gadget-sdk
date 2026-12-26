"""Segmented TTS must serve the first WAV before subsequent synthesis."""
import io
import json
from pathlib import Path
import sys
import threading
import unittest
import urllib.request
import wave
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tts_server import SegmentedSpeech, speech_segments, make_server


def wav(frames=800):
    out = io.BytesIO()
    with wave.open(out, 'wb') as audio:
        audio.setnchannels(1); audio.setsampwidth(2); audio.setframerate(8000)
        audio.writeframes(b'\x01\x00' * frames)
    return out.getvalue()


class Speech:
    engine = 'test'
    sentence_pause = .35
    comma_pause = .12
    def __init__(self): self.calls = []
    def synthesize(self, text):
        self.calls.append(text)
        return wav()


class SegmentTests(unittest.TestCase):
    def test_first_segment_is_bounded_and_text_is_preserved(self):
        text = '\u8fd9\u662f\u4e00\u6bb5\u5f88\u957f\u7684\u56de\u7b54\uff0c' * 20 + '\u4ed6\u8bf4\uff1a"\u7ed3\u675f\u4e86\uff01"'
        parts = speech_segments(text)
        self.assertLessEqual(len(parts[0]), 40)
        self.assertTrue(all(len(part) <= 88 for part in parts))
        self.assertEqual(''.join(parts), text)
        self.assertNotIn('"', parts)

    def test_continuation_is_lazy_single_use_and_ordered(self):
        speech = Speech(); session = SegmentedSpeech(speech)
        data, token, index = session.synthesize('\u7b2c\u4e00\u53e5\u3002\u7b2c\u4e8c\u53e5\u3002')
        self.assertEqual(speech.calls, ['\u7b2c\u4e00\u53e5\u3002'])
        self.assertEqual(index, 1)
        with wave.open(io.BytesIO(data)) as audio:
            self.assertEqual(audio.getnframes(), 800 + 2800)
        data, last, index = session.synthesize(token=token)
        self.assertEqual(speech.calls, ['\u7b2c\u4e00\u53e5\u3002', '\u7b2c\u4e8c\u53e5\u3002'])
        self.assertIsNone(last); self.assertEqual(index, 2)
        with wave.open(io.BytesIO(data)) as audio: self.assertEqual(audio.getnframes(), 800)
        with self.assertRaises(ValueError): session.synthesize(token=token)
        self.assertFalse(session.pending)

    def test_comma_clause_uses_short_pause(self):
        speech = Speech(); session = SegmentedSpeech(speech)
        data, token, _ = session.synthesize('\u7b2c\u4e00\u6bb5\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\uff0c\u7b2c\u4e8c\u6bb5\u4e5f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u5f88\u957f\u3002')
        with wave.open(io.BytesIO(data)) as audio:
            self.assertEqual(audio.getnframes(), 800 + round(.12 * 8000))
        self.assertIsNotNone(token)

    def test_boundary_pause_recognizes_dashes_and_sentence_terminators(self):
        speech = Speech(); speech.dash_pause = .28
        session = SegmentedSpeech(speech)
        data, token, _ = session.synthesize('\u4f60\u597d\u2014\u2014\u3002\u4e0b\u4e00\u53e5\u3002')
        # A sentence terminator takes precedence over the internal dash.
        with wave.open(io.BytesIO(data)) as audio:
            self.assertEqual(audio.getnframes(), 800 + 2800)
        self.assertIsNotNone(token)
        from tts_server import speech_pause
        self.assertEqual(speech_pause('\u89e3\u91ca\u2014\u2014\u201d', speech), .28)
        self.assertEqual(speech_pause('\u77ed\u8bed\uff0c', speech), .12)

    def test_expiry_capacity_and_total_audio_limit(self):
        speech = Speech(); session = SegmentedSpeech(speech)
        _, token, _ = session.synthesize('\u4e00\u53e5\u3002\u4e24\u53e5\u3002')
        rest, total, index, _ = session.pending[token]
        session.pending[token] = (rest, total, index, -1000000)
        with self.assertRaises(ValueError): session.synthesize(token=token)
        _, oldest, _ = session.synthesize('\u4e00\u53e5\u3002\u4e24\u53e5\u3002')
        for _ in range(8): session.synthesize('\u4e00\u53e5\u3002\u4e24\u53e5\u3002')
        self.assertEqual(len(session.pending), 8)
        with self.assertRaises(ValueError): session.synthesize(token=oldest)
        speech.synthesize = lambda text: wav(60 * 8000)
        session = SegmentedSpeech(speech)
        _, token, _ = session.synthesize('\u4e00\u53e5\u3002\u4e24\u53e5\u3002')
        with self.assertRaisesRegex(ValueError, '120 seconds'): session.synthesize(token=token)

    def test_next_synthesis_does_not_block_first_wav_download(self):
        speech = Speech(); entered = threading.Event(); release = threading.Event()
        original = speech.synthesize
        def generate(text):
            if len(speech.calls) == 1:
                entered.set()
                if not release.wait(5): raise RuntimeError('test synthesis timeout')
            return original(text)
        speech.synthesize = generate
        with tempfile.TemporaryDirectory() as directory:
            server = make_server('127.0.0.1', 0, 'http://127.0.0.1', directory, speech)
            threading.Thread(target=server.serve_forever, daemon=True).start()
            base = 'http://127.0.0.1:' + str(server.server_port)
            def post(path, body):
                request = urllib.request.Request(base+path, json.dumps(body).encode(), {'Content-Type':'application/json'})
                with urllib.request.urlopen(request, timeout=8) as response: return json.load(response)
            try:
                first = post('/tts', {'text':'\u7b2c\u4e00\u53e5\u3002\u7b2c\u4e8c\u53e5\u3002', 'segmented':True, 'page_breaks':[len('\u7b2c\u4e00\u53e5\u3002'.encode())]})
                self.assertEqual(speech.calls, ['\u7b2c\u4e00\u53e5\u3002'])
                self.assertEqual(first['page'], 0)
                replies = []; failures = []
                def next_request():
                    try: replies.append(post(first['next_url'].split('127.0.0.1', 1)[1], {}))
                    except Exception as error: failures.append(error)
                thread = threading.Thread(target=next_request); thread.start()
                self.assertTrue(entered.wait(2))
                path = first['audio_url'].split('127.0.0.1', 1)[1]
                with urllib.request.urlopen(base+path, timeout=2) as response:
                    self.assertEqual(len(response.read()), first['bytes'])
                release.set(); thread.join(8)
                self.assertFalse(thread.is_alive()); self.assertFalse(failures)
                self.assertNotIn('next_url', replies[0])
                self.assertEqual(replies[0]['page'], 1)
                self.assertEqual(speech.calls, ['\u7b2c\u4e00\u53e5\u3002', '\u7b2c\u4e8c\u53e5\u3002'])
            finally:
                release.set(); server.shutdown(); server.server_close()


if __name__ == '__main__': unittest.main()
