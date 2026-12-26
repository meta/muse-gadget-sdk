"""Verify streaming continuity, gain and image rejection of the PCM interpolator."""
import ctypes
import math
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class State(ctypes.Structure):
    _fields_ = [('history', ctypes.c_int16 * 21), ('head', ctypes.c_uint)]


@unittest.skipUnless(shutil.which('cc'), 'C compiler required')
class ResampleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        library = Path(cls.temp.name) / 'resample.so'
        subprocess.run(['cc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-shared',
                        '-fPIC', str(ROOT / 'components/muse/muse_resample.c'),
                        '-o', str(library)], check=True)
        cls.lib = ctypes.CDLL(str(library))
        cls.lib.muse_resample3_reset.argtypes = [ctypes.POINTER(State)]
        cls.lib.muse_resample3_process.argtypes = [ctypes.POINTER(State),
                ctypes.POINTER(ctypes.c_int16), ctypes.c_size_t,
                ctypes.POINTER(ctypes.c_int16)]

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def convert(self, samples, chunk):
        state = State()
        self.lib.muse_resample3_reset(ctypes.byref(state))
        result = []
        for at in range(0, len(samples), chunk):
            part = samples[at:at + chunk]
            data = (ctypes.c_int16 * len(part))(*part)
            output = (ctypes.c_int16 * (len(part) * 3))()
            self.lib.muse_resample3_process(ctypes.byref(state), data, len(part), output)
            result.extend(output)
        return result

    def test_chunk_boundaries_and_duration(self):
        samples = [int(10000 * math.sin(i * .217)) for i in range(1927)]
        whole = self.convert(samples, len(samples))
        self.assertEqual(len(whole), len(samples) * 3)
        for chunk in (1, 7, 160, 576):
            self.assertEqual(self.convert(samples, chunk), whole)

    def test_dc_gain_silence_and_clipping(self):
        for value in (-32768, -10000, 0, 10000, 32767):
            out = self.convert([value] * 100, 7)
            self.assertTrue(all(v == value for v in out[63:]))
        samples = [32767 if i % 2 else -32768 for i in range(200)]
        out = self.convert(samples, 13)
        self.assertTrue(all(-32768 <= v <= 32767 for v in out))
        self.assertLess(max(abs(v) for v in out[63:]), 10000)

    def test_tone_gain_and_image_rejection(self):
        samples = [round(8000 * math.sin(2 * math.pi * 1000 * i / 8000))
                   for i in range(8100)]
        out = self.convert(samples, 160)[300:24300]
        def amplitude(freq):
            real = sum(v * math.cos(2 * math.pi * freq * i / 24000)
                       for i, v in enumerate(out))
            imag = sum(v * math.sin(2 * math.pi * freq * i / 24000)
                       for i, v in enumerate(out))
            return 2 * math.hypot(real, imag) / len(out)
        fundamental = amplitude(1000)
        self.assertAlmostEqual(fundamental / 8000, 1, delta=.02)
        for image in (7000, 9000):
            self.assertLess(amplitude(image) / fundamental, .005)


if __name__ == '__main__':
    unittest.main()
