"""Reject edited official dependencies and mismatched application and board RF modes."""
import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest

SPEC = importlib.util.spec_from_file_location('validator', Path(__file__).resolve().parents[1] / 'validate_core_build.py')
validator = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(validator)


class BuildContractTests(unittest.TestCase):
    def test_actual_source_and_license_bytes_are_checked(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root/'source.cpp').write_bytes(b'reviewed source')
            (root/'LICENSE').write_bytes(b'public license')
            lock = {'files':[{'path':'source.cpp', 'sha256':hashlib.sha256(b'reviewed source').hexdigest()}],
                    'license_sha256':hashlib.sha256(b'public license').hexdigest()}
            validator.validate_sources(root, lock)
            (root/'source.cpp').write_bytes(b'changed source')
            with self.assertRaisesRegex(RuntimeError, 'source mismatch'):
                validator.validate_sources(root, lock)
            (root/'source.cpp').write_bytes(b'reviewed source')
            (root/'LICENSE').unlink()
            with self.assertRaisesRegex(RuntimeError, 'LICENSE mismatch'):
                validator.validate_sources(root, lock)

    def test_sdk_startup_and_rf_topology_are_required(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root/'generated').mkdir()
            config = root/'generated/autoconfig.def'
            commands = [{'file':'/project/main.c', 'command':'cc -DCONFIG_MUSE_STANDALONE_DUAL_ANT=1'}]
            config.write_text('CONFIG_CHIP="bl618dg"\n')
            with self.assertRaisesRegex(RuntimeError, 'SYSINIT'):
                validator.validate_rf(root, commands)
            config.write_text('CONFIG_SYSINIT=y\nCONFIG_CHIP="bl618dg"\nCONFIG_COEX_BOARD_TOPOLOGY_COMBO=y\n')
            with self.assertRaisesRegex(RuntimeError, 'RF topology mismatch'):
                validator.validate_rf(root, commands)
            dual = 'CONFIG_SYSINIT=y\nCONFIG_CHIP="bl618dg"\nCONFIG_COEX_BOARD_TOPOLOGY_STANDALONE_DUAL_ANT=y\n'
            config.write_text(dual)
            with self.assertRaisesRegex(RuntimeError, 'board approval'):
                validator.validate_rf(root, commands)
            config.write_text(dual + 'CONFIG_COEX_DUAL_ANT_EXPERIMENTAL=y\n')
            self.assertEqual(validator.validate_rf(root, commands), 'standalone_dual_ant')


if __name__ == '__main__':
    unittest.main()
