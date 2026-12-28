"""Reject out-of-tree dependencies and mismatched application and board RF modes."""
import importlib.util
from pathlib import Path
import tempfile
import unittest

SPEC = importlib.util.spec_from_file_location('validator', Path(__file__).resolve().parents[1] / 'validate_core_build.py')
validator = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(validator)


class BuildContractTests(unittest.TestCase):
    def test_shared_sources_come_from_this_checkout(self):
        root = Path(__file__).resolve().parents[3]
        esp = root / 'esp32'
        files = list((esp / 'components/noise_core/src').glob('*.cpp'))
        files += [esp / 'main' / name for name in (
            'pairing_transcript.c', 'pairing_signer_policy.c', 'net_discovery.c')]
        files.append(esp / 'components/minimp3/src/minimp3.c')
        commands = [{'directory': str(root), 'file': str(path)} for path in files]
        validator.validate_sources(root, commands, media=True, home_link=True)
        for row in commands[-4:]:
            with self.subTest(source=row['file']):
                other = {'directory': str(root), 'file': Path(row['file']).name}
                with self.assertRaisesRegex(RuntimeError, 'in-tree source'):
                    validator.validate_sources(root, commands + [other], media=True, home_link=True)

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
