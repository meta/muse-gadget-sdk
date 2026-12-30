#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define MUSE_FONT_CJK_BLOCK_GLYPHS 64U
#define MUSE_FONT_CJK_HEIGHT 19U
#define MUSE_FONT_CJK_GLYPH_BYTES (MUSE_FONT_CJK_HEIGHT * 2U)
#define MUSE_FONT_CJK_BLOCK_BYTES (MUSE_FONT_CJK_BLOCK_GLYPHS * MUSE_FONT_CJK_GLYPH_BYTES)
extern const unsigned muse_font_cjk_count;
extern const uint16_t muse_font_cjk_codes[];
extern const uint32_t muse_font_cjk_offsets[];
extern const uint8_t muse_font_cjk_packed[];
/* Independent blocks; output capacity is always BLOCK_BYTES, final block may
 * contain fewer glyphs. No allocation, global cache or shared decoder state. */
bool muse_font_cjk_decode_block(unsigned block, uint8_t *out, size_t capacity);
/* Original 16x16 monochrome UI symbols, separate from the generated CJK font. */
const uint8_t *muse_font_symbol_glyph(uint32_t code);
