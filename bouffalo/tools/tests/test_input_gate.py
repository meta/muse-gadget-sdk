"""Execute the firmware's actual PTT gate with a native C harness."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class InputGateTests(unittest.TestCase):
    def test_ptt_pairing_cancel_and_bounce(self):
        compiler = shutil.which('cc')
        self.assertIsNotNone(compiler, 'native C compiler required')
        code = r'''
#include <assert.h>
#include "muse_input_gate.h"
int main(void) {
    muse_input_gate_t g={0};
    /* A held PTT switch at startup cannot record. */
    assert(muse_input_gate_step(&g,1,0,0,0)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,1,0,0,90000)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,0,0,0,100000)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,0,0,0,140000)==MUSE_KEY_NONE);
    /* Contact bounce is suppressed, then one down/up pair. */
    assert(muse_input_gate_step(&g,1,0,0,150000)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,0,0,0,160000)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,1,0,0,170000)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,1,0,0,210000)==MUSE_KEY_DOWN);
    assert(muse_input_gate_step(&g,1,0,0,500000)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,0,0,0,510000)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,0,0,0,550000)==MUSE_KEY_UP);
    muse_input_gate_step(&g,1,0,0,560000);
    assert(muse_input_gate_step(&g,1,0,0,600000)==MUSE_KEY_DOWN);
    /* Pairing preempts a held physical OR software key: cancel, never up. */
    assert(muse_input_gate_step(&g,1,1,1,610000)==MUSE_KEY_CANCEL);
    assert(muse_input_gate_step(&g,0,1,1,700000)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,1,1,1,800000)==MUSE_KEY_NONE);
    /* Confirmation hold is not handed to PTT; stable release required. */
    assert(muse_input_gate_step(&g,1,0,2,900000)==MUSE_KEY_NONE);
    assert(muse_input_gate_step(&g,1,0,2,1000000)==MUSE_KEY_NONE);
    muse_input_gate_step(&g,0,0,2,1010000);
    muse_input_gate_step(&g,0,0,2,1050000);
    muse_input_gate_step(&g,1,0,2,1060000);
    assert(muse_input_gate_step(&g,1,0,2,1100000)==MUSE_KEY_DOWN);
    /* Explicit cancel must not restart a held key or submit on release. */
    assert(muse_input_gate_step(&g,1,0,3,1110000)==MUSE_KEY_CANCEL);
    assert(muse_input_gate_step(&g,1,0,3,1200000)==MUSE_KEY_NONE);
    muse_input_gate_step(&g,0,0,3,1210000);
    assert(muse_input_gate_step(&g,0,0,3,1250000)==MUSE_KEY_NONE);
    /* Even a pairing/cancel epoch entirely between polls disarms the key. */
    muse_input_gate_step(&g,1,0,3,1260000);
    assert(muse_input_gate_step(&g,1,0,3,1300000)==MUSE_KEY_DOWN);
    assert(muse_input_gate_step(&g,1,0,5,1310000)==MUSE_KEY_CANCEL);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            source = Path(d) / 'test.c'
            binary = Path(d) / 'test'
            source.write_text(code)
            subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'components/muse'), str(source), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
