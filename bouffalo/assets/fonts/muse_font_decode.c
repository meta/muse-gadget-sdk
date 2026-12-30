#include "muse_font_cjk.h"

const uint8_t *muse_font_symbol_glyph(uint32_t code)
{
    /* Hand-drawn check marks, with the same row-major layout as CJK glyphs. */
    static const uint8_t check[32] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06,
        0x00, 0x0c, 0x00, 0x18, 0x00, 0x30, 0x00, 0x60,
        0x30, 0xc0, 0x19, 0x80, 0x0f, 0x00, 0x06, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    static const uint8_t heavy_check[32] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0e,
        0x00, 0x1c, 0x00, 0x38, 0x00, 0x70, 0x00, 0xe0,
        0x71, 0xc0, 0x3b, 0x80, 0x1f, 0x00, 0x0e, 0x00,
        0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    if (code == 0x2713)
        return check;
    if (code == 0x2714)
        return heavy_check;
    return NULL;
}

bool muse_font_cjk_decode_block(unsigned block, uint8_t *out, size_t capacity)
{
    unsigned blocks=(muse_font_cjk_count+MUSE_FONT_CJK_BLOCK_GLYPHS-1)/MUSE_FONT_CJK_BLOCK_GLYPHS;
    if(!out || block>=blocks || capacity<MUSE_FONT_CJK_BLOCK_BYTES)return false;
    size_t glyphs=muse_font_cjk_count-block*MUSE_FONT_CJK_BLOCK_GLYPHS;
    if(glyphs>MUSE_FONT_CJK_BLOCK_GLYPHS)glyphs=MUSE_FONT_CJK_BLOCK_GLYPHS;
    size_t needed=glyphs*MUSE_FONT_CJK_GLYPH_BYTES,at=0;
    const uint8_t *p=muse_font_cjk_packed+muse_font_cjk_offsets[block];
    const uint8_t *end=muse_font_cjk_packed+muse_font_cjk_offsets[block+1];
    while(at<needed){
        if(p>=end)return false;
        unsigned flags=*p++;
        for(unsigned bit=0;bit<8 && at<needed;bit++){
            if(flags & (1U<<bit)){
                if(p>=end)return false;
                out[at++]=*p++;
            }else{
                if(end-p<2)return false;
                unsigned token=p[0]|((unsigned)p[1]<<8);p+=2;
                size_t distance=(token>>4)+1,length=(token&15)+3;
                if(distance>at || length>needed-at)return false;
                while(length--){out[at]=out[at-distance];at++;}
            }
        }
    }
    return p==end;
}
