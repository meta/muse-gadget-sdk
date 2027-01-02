"""Compare streamed upload bytes against an independent full WAV encoder."""
import ctypes
import io
from pathlib import Path
import random
import shutil
import struct
import subprocess
import tempfile
import unittest
import wave

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which('cc'), 'C compiler required')
class VoiceWavTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        library = Path(cls.temp.name) / 'voice_wav.so'
        subprocess.run(['cc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-shared',
                        '-fPIC', str(ROOT / 'components/muse/muse_voice_wav.c'),
                        '-o', str(library)], check=True)
        cls.read = ctypes.CDLL(str(library)).muse_voice_wav_read
        cls.read.argtypes = [ctypes.POINTER(ctypes.c_int16), ctypes.c_size_t,
                            ctypes.c_size_t, ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t]
        cls.read.restype = ctypes.c_size_t

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    @staticmethod
    def reference(samples):
        expanded = []
        for i, a in enumerate(samples):
            b = samples[min(i + 1, len(samples) - 1)]
            value = a + b
            average = value // 2 if value >= 0 else -((-value) // 2)
            expanded.extend((a, average))
        output = io.BytesIO()
        with wave.open(output, 'wb') as wav:
            wav.setnchannels(1)
            wav.setsampwidth(2)
            wav.setframerate(16000)
            wav.writeframes(struct.pack('<' + 'h' * len(expanded), *expanded))
        return output.getvalue()

    def test_exact_bytes_at_arbitrary_chunk_boundaries(self):
        rng = random.Random(17)
        samples = [-32768, 32767, -1, 0, 1] + [rng.randrange(-32768, 32768) for _ in range(1700)]
        pcm = (ctypes.c_int16 * len(samples))(*samples)
        expected = self.reference(samples)
        for chunk in (1, 3, 43, 44, 45, 3072, 8192):
            with self.subTest(chunk=chunk):
                out = (ctypes.c_uint8 * chunk)()
                actual = bytearray()
                while True:
                    n = self.read(pcm, len(samples), len(actual), out, chunk)
                    if not n:
                        break
                    actual.extend(bytes(out[:n]))
                self.assertEqual(actual, expected)

    def test_full_fifteen_seconds(self):
        samples = [((i * 173) % 65536) - 32768 for i in range(120000)]
        pcm = (ctypes.c_int16 * len(samples))(*samples)
        out = (ctypes.c_uint8 * 3072)()
        actual = bytearray()
        while len(actual) < 480044:
            n = self.read(pcm, len(samples), len(actual), out, len(out))
            self.assertGreater(n, 0)
            actual.extend(bytes(out[:n]))
        self.assertEqual(actual, self.reference(samples))
        self.assertEqual(self.read(pcm, len(samples), len(actual), out, len(out)), 0)

    def test_invalid_ranges(self):
        pcm = (ctypes.c_int16 * 1)(-7)
        out = (ctypes.c_uint8 * 64)()
        for pointer, count, offset, target, capacity in (
                (None, 1, 0, out, 64), (pcm, 0, 0, out, 64),
                (pcm, 120001, 0, out, 64), (pcm, 1, 0, None, 64),
                (pcm, 1, 48, out, 64), (pcm, 1, 999999, out, 64),
                (pcm, 1, 0, out, 0)):
            self.assertEqual(self.read(pointer, count, offset, target, capacity), 0)


if __name__ == '__main__':
    unittest.main()
