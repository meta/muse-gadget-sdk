"""Regression checks on the actual firmware font, independent of host fonts."""
from pathlib import Path
import re
import functools
import hashlib
import subprocess
import tempfile
import unittest

HEIGHT = 19
GLYPH_BYTES = HEIGHT * 2
SOURCE = Path(__file__).resolve().parents[2] / 'assets/fonts/muse_font_cjk.c'


@functools.lru_cache(maxsize=1)
def glyphs():
    text = SOURCE.read_text()
    codes = [int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]+)',
             text.split('muse_font_cjk_codes[', 1)[1].split('={', 1)[1].split('};', 1)[0])]
    harness = r"""
#include <stdio.h>
#include "muse_font_cjk.h"
int main(void) {
    const uint8_t *check = muse_font_symbol_glyph(0x2713);
    const uint8_t *heavy = muse_font_symbol_glyph(0x2714);
    if (!check || !heavy || muse_font_symbol_glyph(0x1234)) return 7;
    for (unsigned i = 0; i < 32; i++)
        if ((check[i] & heavy[i]) != check[i]) return 8;
    if (!check[21] && !check[20]) return 9;
    uint8_t data[MUSE_FONT_CJK_BLOCK_BYTES];
    unsigned blocks=(muse_font_cjk_count+63)/64;
    if(muse_font_cjk_decode_block(blocks,data,sizeof(data)))return 2;
    if(muse_font_cjk_decode_block(0,data,sizeof(data)-1))return 3;
    if(muse_font_cjk_decode_block(0,NULL,sizeof(data)))return 4;
    /* Decode out of order as the UI does when switching between glyphs. */
    for(unsigned b=blocks;b-->0;)if(!muse_font_cjk_decode_block(b,data,sizeof(data)))return 5;
    for(unsigned b=0;b<blocks;b++){
        if(!muse_font_cjk_decode_block(b,data,sizeof(data)))return 1;
        unsigned count=muse_font_cjk_count-b*64;if(count>64)count=64;
        if(fwrite(data,MUSE_FONT_CJK_GLYPH_BYTES,count,stdout)!=count)return 6;
    }
    return 0;
}
"""
    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory) / 'decode.c'; binary = Path(directory) / 'decode'
        source.write_text(harness)
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-I', str(SOURCE.parent), str(source), str(SOURCE),
                        str(SOURCE.parent / 'muse_font_decode.c'), '-o', str(binary)], check=True)
        raw = subprocess.check_output([str(binary)])
    # Fixed digest of the source-row bitmap BEFORE compression.
    # Do not regenerate this assertion from the packed data or provenance.
    assert hashlib.sha256(raw).hexdigest() == '925d93dc32f9a6c7964181eee845937c1537ba3adac1f97924e6cd86d53c04c8'
    return codes, [raw[at:at+GLYPH_BYTES] for at in range(0, len(raw), GLYPH_BYTES)]


class FontTests(unittest.TestCase):
    def setUp(self):
        self.codes, self.rows = glyphs()
        self.font = dict(zip(self.codes, self.rows))

    def bounds(self, char):
        data = self.font[ord(char)]
        ys = [y for y in range(HEIGHT) if any(data[2*y:2*y+2])]
        return min(ys), max(ys)

    def test_complete_sorted_coverage(self):
        expected = set()
        for lead in range(0xa1, 0xf8):
            for trail in range(0xa1, 0xff):
                try: expected.add(ord(bytes((lead, trail)).decode('gb2312')))
                except UnicodeDecodeError: pass
        self.assertEqual(self.codes, sorted(expected | {0x2013, 0x2014}))
        self.assertEqual(len(self.codes), len(self.rows))
        self.assertTrue(all(len(row) == GLYPH_BYTES for row in self.rows))

    def test_horizontal_marks_in_middle(self):
        for char in '\u4e00\u2014\u2013\u2015\u2026':
            low, high = self.bounds(char)
            self.assertGreaterEqual(low, 5, char)
            self.assertLessEqual(high, 11, char)

    def test_low_punctuation_and_high_quotes(self):
        for char in '\uff0c\u3002\u3001':
            low, high = self.bounds(char)
            self.assertGreaterEqual(low, 9, char)
            self.assertGreaterEqual(high, 14, char)
        for char in '\u201c\u201d\u2018\u2019':
            self.assertLessEqual(self.bounds(char)[1], 7, char)

    def test_full_stop_has_enclosed_hollow_center(self):
        data = self.font[0x3002]
        ink = {(x, y) for y in range(HEIGHT) for x in range(16)
               if data[y*2 + x//8] & (0x80 >> (x % 8))}
        # Flood background from the cell border. A hollow circle must leave
        # at least one unpainted center pixel unreachable from outside.
        outside = set(); pending = [(0, 0)]
        while pending:
            x, y = pending.pop()
            if not (0 <= x < 16 and 0 <= y < HEIGHT) or (x, y) in ink or (x, y) in outside:
                continue
            outside.add((x, y))
            pending.extend(((x-1, y), (x+1, y), (x, y-1), (x, y+1)))
        hollow = {(x, y) for y in range(HEIGHT) for x in range(16)} - ink - outside
        self.assertTrue(hollow, 'full stop is open or solid instead of a hollow ring')


if __name__ == '__main__':
    unittest.main()
