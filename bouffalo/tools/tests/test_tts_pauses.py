"""Check sentence boundaries and actual WAV assembly using deterministic PCM."""
import io
from pathlib import Path
import sys
import threading
from types import SimpleNamespace
import unittest
import wave

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tts_server import NeuralSpeech, speech_sentences, speech_phrases


class SentenceTests(unittest.TestCase):
    def test_chinese_quotes_and_repeated_marks(self):
        self.assertEqual(speech_sentences('\u4ed6\u8bf4\uff1a\u201c\u4f60\u597d\uff01\u201d\u7136\u540e\u7b11\u4e86\u3002\u518d\u89c1\u2026\u2026'),
                         ['\u4ed6\u8bf4\uff1a\u201c\u4f60\u597d\uff01\u201d', '\u7136\u540e\u7b11\u4e86\u3002', '\u518d\u89c1\u2026\u2026'])

    def test_ascii_closing_quotes_stay_with_sentence(self):
        self.assertEqual(speech_sentences('\u4ed6\u8bf4\uff1a"\u4f60\u597d\uff01"'), ['\u4ed6\u8bf4\uff1a"\u4f60\u597d\uff01"'])
        self.assertEqual(speech_sentences("He said 'Hi!' Next."), ["He said 'Hi!'", 'Next.'])
        self.assertEqual(speech_sentences('He said "Hi." Next.'), ['He said "Hi."', 'Next.'])

    def test_punctuation_only_fragments_are_not_synthesized(self):
        self.assertEqual(speech_sentences('\u4f60\u597d\u3002\n"\n\u2026\u2026'), ['\u4f60\u597d\u3002'])
        self.assertEqual(speech_sentences('"\u2026\u2026\uff01'), [])

    def test_decimal_and_latin(self):
        self.assertEqual(speech_sentences('\u503c\u4e3a3.14\u3002Hello! Next sentence. Done.'),
                         ['\u503c\u4e3a3.14\u3002', 'Hello!', 'Next sentence.', 'Done.'])

    def test_commas_stay_in_sentence(self):
        self.assertEqual(speech_sentences('\u5148\u8d70\u8def\uff0c\u518d\u4f11\u606f\uff0c\u6ce8\u610f\u547c\u5438\u3002'), ['\u5148\u8d70\u8def\uff0c\u518d\u4f11\u606f\uff0c\u6ce8\u610f\u547c\u5438\u3002'])
        self.assertEqual(speech_sentences('\n\u7b2c\u4e00\u884c\n\n\u7b2c\u4e8c\u884c'), ['\u7b2c\u4e00\u884c', '\u7b2c\u4e8c\u884c'])

    def test_wav_has_silence_between_sentences_only(self):
        import numpy as np
        engine = NeuralSpeech.__new__(NeuralSpeech)
        engine.np = np; engine.lock = threading.Lock(); engine.speed = .9; engine.sentence_pause = .35
        engine.resample_poly = lambda data, up, down: data
        seen = []
        def generate(text, sid, speed, callback):
            seen.append(text)
            pcm = np.full(800, .25, dtype=np.float32)
            self.assertEqual(callback(pcm, 1), 1)
            return SimpleNamespace(samples=pcm, sample_rate=8000)
        engine.tts = SimpleNamespace(sample_rate=8000, generate=generate)
        with wave.open(io.BytesIO(engine.synthesize('\u7b2c\u4e00\u53e5\u3002\u7b2c\u4e8c\u53e5\u3002'))) as audio:
            self.assertEqual((audio.getframerate(), audio.getnchannels(), audio.getsampwidth()), (8000, 1, 2))
            pcm = np.frombuffer(audio.readframes(audio.getnframes()), dtype='<i2')
        self.assertEqual(seen, ['\u7b2c\u4e00\u53e5\u3002', '\u7b2c\u4e8c\u53e5\u3002'])
        self.assertEqual(len(pcm), 800 + 2800 + 800)
        self.assertTrue(np.all(pcm[:800] != 0))
        self.assertTrue(np.all(pcm[800:3600] == 0))
        self.assertTrue(np.all(pcm[3600:] != 0))
        with wave.open(io.BytesIO(engine.synthesize('\u4e00\u53e5\u8bdd\uff0c\u542b\u9017\u53f7\u3002'))) as audio:
            self.assertEqual(audio.getnframes(), 800 + 1600 + 800)
        seen.clear()
        with wave.open(io.BytesIO(engine.synthesize('\u5148\u8d70\u8def\uff0c\u518d\u4f11\u606f\u2014\u2014\u6162\u6162\u547c\u5438\u3002'))) as audio:
            pcm = np.frombuffer(audio.readframes(audio.getnframes()), dtype='<i2')
        self.assertEqual(seen, ['\u5148\u8d70\u8def\uff0c', '\u518d\u4f11\u606f\u2014\u2014', '\u6162\u6162\u547c\u5438\u3002'])
        self.assertEqual(len(pcm), 3 * 800 + 1600 + 2240)
        self.assertTrue(np.all(pcm[800:2400] == 0))
        self.assertTrue(np.all(pcm[3200:5440] == 0))
        self.assertTrue(np.all(pcm[-800:] != 0))

    def test_phrase_boundaries_preserve_times_numbers_and_hyphenated_words(self):
        self.assertEqual(speech_phrases('12:30\u559d1,000\u6beb\u5347\u6c34\uff0c\u6563\u6b651\u20135\u5206\u949f\u2014\u2014\u6ce8\u610f\u547c\u5438\u3002'),
                         ['12:30\u559d1,000\u6beb\u5347\u6c34\uff0c', '\u6563\u6b651\u20135\u5206\u949f\u2014\u2014', '\u6ce8\u610f\u547c\u5438\u3002'])
        self.assertEqual(speech_phrases('USB-C\u63a5\u53e3\uff0c\u91cd\u8bd5--\u5b8c\u6210\u3002'),
                         ['USB-C\u63a5\u53e3\uff0c', '\u91cd\u8bd5--', '\u5b8c\u6210\u3002'])

    def test_pause_duration_counts_towards_limit(self):
        import numpy as np
        engine = NeuralSpeech.__new__(NeuralSpeech)
        engine.np = np; engine.lock = threading.Lock(); engine.speed = .9; engine.sentence_pause = .35
        engine.resample_poly = lambda data, up, down: data
        def generate(text, sid, speed, callback):
            pcm = np.zeros(60 * 8000, dtype=np.float32)
            callback(pcm, 1)
            return SimpleNamespace(samples=pcm, sample_rate=8000)
        engine.tts = SimpleNamespace(sample_rate=8000, generate=generate)
        with self.assertRaisesRegex(ValueError, 'including pauses'):
            engine.synthesize('\u7b2c\u4e00\u53e5\u3002\u7b2c\u4e8c\u53e5\u3002')


if __name__ == '__main__':
    unittest.main()
