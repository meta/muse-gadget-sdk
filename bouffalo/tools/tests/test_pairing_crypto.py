"""Run port ECDH/HKDF/GCM with the SDK's portable mbedTLS and official vectors."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_paths import BOUFFALO_SDK_ROOT as SDK, MUSE_SDK_ROOT, ROOT


class PairingCryptoTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        mbedtls = SDK/'components/crypto/mbedtls/mbedtls_v3'
        cjson = SDK/'components/utils/cjson'
        if not (mbedtls/'library/ecp.c').is_file():
            raise RuntimeError('Set BL_SDK_BASE to the target SDK with portable mbedTLS sources')
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        cls.binary = Path(cls.directory.name)/'pairing_crypto'
        sources = ('aes cipher cipher_wrap gcm ecp ecp_curves bignum bignum_core '
                   'bignum_mod bignum_mod_raw md sha256 platform_util base64 constant_time').split()
        # Real mbedTLS headers precede lightweight cloud-test fakes.
        esp32 = MUSE_SDK_ROOT / 'esp32/main'
        command = [os.environ.get('CC', 'cc'), '-std=c11', '-O1', '-ffunction-sections',
                   '-fdata-sections', '-DMBEDTLS_CONFIG_FILE="mbedtls_pairing_config.h"',
                   '-I'+str(mbedtls/'include'), '-I'+str(ROOT/'tools/tests'),
                   '-I'+str(ROOT/'tools/tests/core_fakes'), '-I'+str(ROOT/'port'), '-I'+str(esp32), '-I'+str(cjson),
                   str(ROOT/'tools/tests/core_crypto_harness.c'), str(esp32/'pairing_transcript.c'),
                   str(esp32/'pairing_signer_policy.c'), str(ROOT/'port/muse_json.c'), str(cjson/'cJSON.c')]
        command += [str(mbedtls/'library'/(name+'.c')) for name in sources]
        command += ['-Wl,--gc-sections', '-o', str(cls.binary)]
        subprocess.run(command, check=True, capture_output=True, text=True)

    def test_official_key_material_records_and_rejection(self):
        vectors = json.loads((ROOT/'tools/tests/vectors/link_pairing_v5.json').read_text())['vectors']
        for vector in vectors:
            with self.subTest(vector=vector['name']):
                # Use each upstream transcript hash as input to the production
                # derivation. Fleet proof generation is not under test here.
                result = subprocess.run([self.binary, json.dumps(vector)], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout+result.stderr)


if __name__ == '__main__':
    unittest.main()
