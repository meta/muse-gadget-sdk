"""Run the firmware's Wi-Fi verification and provisioning rollback against a simulated station."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


def run_harness(mode):
    compiler = shutil.which('cc')
    if compiler is None:
        raise unittest.SkipTest('native C compiler required')
    source = (ROOT / 'port/muse_cloud.c').read_text()
    start = source.index('static const char *connect_wifi_verified(')
    end = source.index('static void provision_task(', start)
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / 'wifi_verify_impl.h').write_text(source[start:end])
        binary = Path(d) / 'test'
        subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', d,
                        str(ROOT / 'tools/tests/core_wifi_verify_harness.c'), '-o', str(binary)],
                       check=True)
        return subprocess.run([str(binary), mode], capture_output=True, text=True)


class WifiVerifyTests(unittest.TestCase):
    def test_same_ssid_wrong_password_is_not_saved(self):
        result = run_harness('verify')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('verification PASS', result.stdout)

    def test_failure_after_join_restores_saved_network(self):
        result = run_harness('rollback')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('rollback PASS', result.stdout)


if __name__ == '__main__':
    unittest.main()
