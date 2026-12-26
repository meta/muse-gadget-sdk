# Font storage and generation

The 16x16 monochrome font covers GB2312 plus U+2013 and U+2014, totaling 7447
glyphs. Each unpacked glyph uses 32 bytes. font_provenance.json records the
original Noto font hash, face index, generation parameters and license.

The decoder also provides original hand-drawn 16x16 check marks for U+2713
and U+2714 (64 bytes in total). These are separate from the generated Noto
data and require no heap allocation. The renderer ignores U+FE0E/U+FE0F
presentation selectors because the display uses monochrome glyphs.

Code points are sorted uint16 values. Pixel data is LZSS-compressed in independent
blocks of 64 glyphs. Each eight tokens starts with a flag byte, least significant
bit first: 1 is a literal byte; 0 is a little-endian two-byte reference with a
12-bit distance-minus-one and a 4-bit length-minus-three. References may overlap
but do not cross blocks. The offset table includes the final end offset.

Raw pixels occupy 238304 bytes; packed pixels occupy 177745 bytes, with a
472-byte offset table and a 14894-byte code-point table. The decoder uses a
caller-owned buffer without allocation or shared mutable state. The renderer
uses a 2048-byte PSRAM block cache under its display lock; glyph pointers remain
valid only until the next lookup. Compression preserves the reference pixels.

```sh
python3 tools/generate_cjk_font.py --font /path/to/NotoSansCJK-Regular.ttc
python3 -m unittest discover -s tools/tests -p test_cjk_font.py -v
```

Generation requires Pillow and the matching original font, acquired separately.
Native tests execute the production decoder and check all pixels against the
reference hash, coverage, punctuation placement and malformed block requests.
Review reference changes independently when intentionally changing glyphs.
LICENSE_CJK retains the upstream copyright and license terms; the duplicate
non-Latin spelling of a packaging contributor's name is represented by the
Latin spelling already present in the notice.
