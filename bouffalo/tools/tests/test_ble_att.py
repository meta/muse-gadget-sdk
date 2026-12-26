"""Execute the production ATT receive callback with fake stack delivery.

The exact callback/reset bodies are compiled from muse_ble.c; no replacement
state machine. This tests offsets and resets, not controller/SDK cancellation.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_paths import BOUFFALO_SDK_ROOT as SDK, ROOT


class BleAttTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = (ROOT / 'port/muse_ble.c').read_text()
        reset = source.split('static void att_rx_reset(void)', 1)[1].split('static QueueHandle_t commands;', 1)[0]
        callback = source.split('static int rx_write(', 1)[1].split('static void cache_status(', 1)[0]
        header = (SDK / 'components/wireless/bluetooth/blestack/src/include/bluetooth/gatt.h').read_text()
        flags = header.split('/* GATT attribute write flags */', 1)[1].split('/** @brief GATT Attribute structure.', 1)[0]
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        directory = Path(cls.directory.name)
        (directory / 'callback.c').write_text(r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
typedef uint8_t u8_t;
typedef uint16_t u16_t;
struct bt_conn { int unused; };
struct bt_gatt_attr { int unused; };
#define BIT(n) (1U << (n))
#define RX_MAX 8192
#define BT_GATT_ERR(n) (-(n))
#define BT_ATT_ERR_INVALID_OFFSET 7
static uint8_t att_rx_buf[RX_MAX];
static size_t att_prepared, att_received;
static int dispatches, dispatch_error;
static unsigned delivered_len;
static uint8_t delivered[RX_MAX];
static void mbedtls_platform_zeroize(void *data, size_t len) { memset(data, 0, len); }
static int rx_message_write(const void *data, u16_t len) {
    dispatches++; delivered_len=len; memcpy(delivered,data,len);
    return dispatch_error ? -1 : len;
}
''' + flags + '\nstatic void att_rx_reset(void)' + reset +
            '\nstatic int rx_write(' + callback + r'''
static int write_part(const void *data, unsigned len, unsigned offset, unsigned flags) {
    return rx_write(NULL, NULL, data, len, offset, flags);
}
static void empty(void) {
    assert(!att_prepared && !att_received);
    for (unsigned i=0; i<RX_MAX; i++) assert(!att_rx_buf[i]);
}
static void success(void) {
    int before=dispatches;
    assert(write_part("abc",3,0,BT_GATT_WRITE_FLAG_PREPARE)==0);
    assert(write_part("de",2,3,BT_GATT_WRITE_FLAG_PREPARE)==0);
    assert(dispatches==before);
    assert(write_part("abc",3,0,BT_GATT_WRITE_FLAG_EXECUTE)==3);
    assert(dispatches==before);
    assert(write_part("de",2,3,BT_GATT_WRITE_FLAG_EXECUTE)==2);
    assert(dispatches==before+1 && delivered_len==5 && !memcmp(delivered,"abcde",5));
    empty();
}
int main(int argc,char **argv) {
    assert(argc==2);
    if (!strcmp(argv[1],"offsets")) {
        assert(write_part("x",1,1,BT_GATT_WRITE_FLAG_PREPARE)<0); empty();
        assert(write_part("abc",3,0,BT_GATT_WRITE_FLAG_PREPARE)==0);
        assert(write_part("x",1,2,BT_GATT_WRITE_FLAG_PREPARE)<0); empty();
        assert(write_part("",0,0,BT_GATT_WRITE_FLAG_PREPARE)<0); empty();
        static uint8_t limit[RX_MAX];
        assert(write_part(limit,RX_MAX,0,BT_GATT_WRITE_FLAG_PREPARE)==0);
        assert(write_part("x",1,RX_MAX,BT_GATT_WRITE_FLAG_PREPARE)<0); empty();
        assert(write_part("abc",3,0,BT_GATT_WRITE_FLAG_EXECUTE)<0); empty();
        assert(write_part("abc",3,0,BT_GATT_WRITE_FLAG_PREPARE)==0);
        assert(write_part("x",1,1,BT_GATT_WRITE_FLAG_EXECUTE)<0); empty();
        assert(write_part("ab",2,0,BT_GATT_WRITE_FLAG_PREPARE)==0);
        assert(write_part("abc",3,0,BT_GATT_WRITE_FLAG_EXECUTE)<0); empty();
        assert(dispatches==0); success();
    } else {
        /* Stale prepared state is replaced by the next offset-zero prepare. */
        assert(write_part("old",3,0,BT_GATT_WRITE_FLAG_PREPARE)==0);
        success();
        /* Ordinary writes reset ATT assembly, including rejected offsets. */
        assert(write_part("old",3,0,BT_GATT_WRITE_FLAG_PREPARE)==0);
        assert(write_part("x",1,1,0)<0); empty();
        assert(write_part("old",3,0,BT_GATT_WRITE_FLAG_PREPARE)==0);
        assert(write_part("q",1,0,0)==1); empty();
        dispatch_error=1;
        assert(write_part("x",1,0,BT_GATT_WRITE_FLAG_PREPARE)==0);
        assert(write_part("x",1,0,BT_GATT_WRITE_FLAG_EXECUTE)<0); empty();
        dispatch_error=0; success();
    }
    return 0;
}
''')
        # Keep the compiled callback limit identical to the production macro.
        rx_limit = next(line for line in source.splitlines() if line.startswith('#define RX_MAX '))
        generated = directory / 'callback.c'
        generated.write_text(generated.read_text().replace('#define RX_MAX 8192', rx_limit))
        cls.binary = directory / 'att'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        str(directory / 'callback.c'), '-o', str(cls.binary)], check=True)

    def test_invalid_offsets_lengths_and_execute_without_prepare(self):
        subprocess.run([self.binary, 'offsets'], check=True, capture_output=True)

    def test_stale_state_dispatch_failure_and_subsequent_valid_transaction(self):
        subprocess.run([self.binary, 'recovery'], check=True, capture_output=True)
