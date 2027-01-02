"""Run the Home Link batch decoder and tunnel state machine on the host."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_paths import BOUFFALO_SDK_ROOT
from validate_control_encoding import extract

ROOT = Path(__file__).resolve().parents[2]
CJSON = BOUFFALO_SDK_ROOT / 'components/utils/cjson'
TUNNEL_STATE_FUNCTIONS = ('muse_home_link_down', 'tunnel_lost', 'muse_home_link_receive',
                          'muse_home_link_response', 'muse_home_link_server_reset',
                          'muse_home_link_tick')


class TunnelWireTests(unittest.TestCase):
    def test_decoder_bounds_and_fuzz(self):
        compiler = shutil.which('cc')
        self.assertIsNotNone(compiler, 'native C compiler required')
        flags = ['-std=c11', '-Wall', '-Wextra', '-Werror']
        probe = subprocess.run([compiler, '-fsanitize=address,undefined', '-x', 'c', '-', '-o', '/dev/null'],
                               input='int main(void){return 0;}', text=True, capture_output=True)
        if probe.returncode == 0:
            flags += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
        with tempfile.TemporaryDirectory() as d:
            binary = Path(d) / 'test'
            subprocess.run([compiler, *flags, '-I', str(ROOT / 'port'),
                            str(ROOT / 'tools/tests/core_tunnel_wire_harness.c'),
                            str(ROOT / 'port/muse_tunnel_wire.c'), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('TUNNEL_WIRE_PASS', result.stdout)

    def test_tunnel_failures_keep_the_control_session(self):
        compiler = shutil.which('cc')
        self.assertIsNotNone(compiler, 'native C compiler required')
        source = ROOT / 'port/muse_home_link.c'
        with tempfile.TemporaryDirectory() as d:
            work = Path(d)
            (work / 'home_link_impl.h').write_text(
                '\n'.join(extract(source, name) for name in TUNNEL_STATE_FUNCTIONS))
            (work / 'cJSON.h').write_text('typedef struct cJSON cJSON;\n')
            binary = work / 'test'
            subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', d,
                            '-I', str(ROOT / 'port'),
                            str(ROOT / 'tools/tests/core_home_link_harness.c'), '-o', str(binary)],
                           check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('HOME_LINK_FAILURE_PASS', result.stdout)

    def test_discovery_result_uses_payload(self):
        compiler = shutil.which('cc')
        self.assertIsNotNone(compiler, 'native C compiler required')
        self.assertTrue((CJSON / 'cJSON.c').is_file(),
                        'Set BL_SDK_BASE to a checkout with components/utils/cjson')
        source = ROOT / 'port/muse_discovery.c'
        with tempfile.TemporaryDirectory() as d:
            work = Path(d)
            (work / 'discovery_result_impl.h').write_text(
                '\n'.join(extract(source, name) for name in ('failure', 'discovery_result')))
            binary = work / 'test'
            subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', d,
                            '-I', str(CJSON), str(ROOT / 'tools/tests/core_discovery_result_harness.c'),
                            str(CJSON / 'cJSON.c'), '-lm', '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('DISCOVERY_RESULT_PASS', result.stdout)


if __name__ == '__main__':
    unittest.main()
