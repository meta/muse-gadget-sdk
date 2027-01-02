"""Run the real renderer/page ownership code with a native framebuffer stub."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from validate_control_encoding import extract
from tts_server import paged_speech_segments

ROOT = Path(__file__).resolve().parents[2]


class ReplyPagingTests(unittest.TestCase):
    @staticmethod
    def renderer(width, height):
        """Native stub around the real renderer and body-text scale rule for a panel size."""
        path = ROOT / 'components/muse/muse_display.c'
        scale_rules = re.findall(r'^#define (?:BODY_SCALE|TEXT_HEIGHT|TEXT_LINE_STEP) .+$',
                                 path.read_text(), re.M)
        if len(scale_rules) != 3:
            raise AssertionError('BODY_SCALE rule not found in muse_display.c')
        functions = '\n'.join(extract(path, name) for name in (
            'utf8_next', 'text_layout', 'text', 'reply_page_locked', 'muse_display_reply',
            'muse_display_reply_breaks', 'muse_display_reply_page'))
        return r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#define W @W@
#define H @H@
@SCALE_RULE@
#define MUSE_DISPLAY_MAX_PAGES 256
#define MUSE_FONT_CJK_HEIGHT 19
#define portMAX_DELAY 0
static bool ready=true, pairing_confirmation;
static unsigned front, presentations;
static uint32_t scene_generation, reply_scene, audio_scene, image_scene;
static char reply_text[2049];
static uint16_t reply_ends[MUSE_DISPLAY_MAX_PAGES], pixels[2][W*H];
static unsigned reply_pages, reply_page;
static const char *mode="animation";
static int display_lock;
static const uint8_t font_ascii_16x8[96*16]={}, cjk[MUSE_FONT_CJK_HEIGHT * 2]={};
static const uint8_t *muse_font_symbol_glyph(uint32_t){return nullptr;}
static const uint8_t *cjk_glyph(uint32_t code){return code<=0xffff?cjk:nullptr;}
static void rectangle(uint16_t *,int,int,int,int,uint32_t){}
static bool present(unsigned,bool){presentations++; return true;}
static void xSemaphoreTake(int,int){}
static void xSemaphoreGive(int){}
'''.replace('@W@', str(width)).replace('@H@', str(height)).replace(
            '@SCALE_RULE@', '\n'.join(scale_rules)) + functions

    @staticmethod
    def run_native(source):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            (work / 'paging.cpp').write_text(source)
            subprocess.run(['c++', '-std=c++17', str(work / 'paging.cpp'),
                            '-o', str(work / 'paging')], check=True)
            return subprocess.run([str(work / 'paging')], check=True, capture_output=True, text=True)

    def test_jpeg_blocks_stay_inside_framebuffer(self):
        source = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#define W 320
#define H 480
#define portMAX_DELAY 0
static uint16_t pixels[2][W * H];
static int display_lock;
typedef struct { int x, y; uint16_t *target; } image_job_t;
typedef struct { image_job_t *device; } JDEC;
typedef struct { uint16_t left, right, top, bottom; } JRECT;
static void xSemaphoreTake(int lock, int timeout) { (void)lock; (void)timeout; }
static void xSemaphoreGive(int lock) { (void)lock; }
static bool job_current(image_job_t *job) { return job != 0; }
static uint16_t native_color(uint32_t rgb) { return rgb; }
""" + extract(ROOT / 'components/muse/muse_display.c', 'jpeg_output') + r"""
int main() {
    image_job_t job = {W - 2, H - 2, pixels[0]};
    JDEC decoder = {&job};
    JRECT area = {0, 1, 0, 1};
    uint8_t rgb[12] = {0,0,1, 0,0,2, 0,0,3, 0,0,4};
    assert(jpeg_output(&decoder, rgb, &area));
    assert(pixels[0][W * H - 1] == 4);
    job.x++;
    assert(!jpeg_output(&decoder, rgb, &area));
    job.x--;
    job.y++;
    assert(!jpeg_output(&decoder, rgb, &area));
    job.y = -1;
    assert(!jpeg_output(&decoder, rgb, &area));
    job.y = 0;
    job.x = -1;
    assert(!jpeg_output(&decoder, rgb, &area));
    assert(pixels[0][W * H - 1] == 4 && pixels[1][0] == 0);
}
"""
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'jpeg.c'
            binary = path.with_suffix('')
            path.write_text(source)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', str(path), '-o', str(binary)], check=True)
            subprocess.run([binary], check=True)

    def test_small_panel_pages_use_native_size_body_text(self):
        # Production picks 16 px glyphs for 320x480: 16 CJK per line, 19 lines per page.
        source = self.renderer(320, 480) + r'''
int main(){
    std::string value;
    for(unsigned i=0;i<305;i++) value+="\u4e00";
    uint32_t owner=muse_display_reply(value.c_str());
    assert(owner && reply_pages==2 && reply_ends[0]==304*3 && reply_ends[1]==305*3);
    value=std::string(32*19+1,'A');
    owner=muse_display_reply(value.c_str());
    assert(owner && reply_pages==2 && reply_ends[0]==32*19);
    puts("REPLY_PAGING_PASS");
}
'''
        self.assertIn('REPLY_PAGING_PASS', self.run_native(source).stdout)

    def test_render_boundaries_and_stale_scene_protection(self):
        source = self.renderer(1024, 600) + r'''
int main(){
    assert(text(nullptr,32,32,"\u2714\ufe0f",2,0xffffff,H-48)==6);
    std::string selectors(14,'\n');
    selectors+="\ufe0f";
    assert(text(nullptr,32,32,selectors.c_str(),2,0xffffff,H-48)==selectors.size());
    std::string value;
    for(unsigned i=0;i<361;i++) value+="\u4e00";
    uint32_t owner=muse_display_reply(value.c_str());
    assert(owner && reply_pages==2 && reply_page==0);
    uint16_t ends[256];
    assert(muse_display_reply_breaks(owner,value.c_str(),ends)==2);
    assert(ends[0]==360*3 && ends[1]==361*3);
    assert(text(nullptr,32,32,value.c_str()+ends[0],2,0xffffff,H-48)==3);
    unsigned shown=presentations;
    muse_display_reply_page(owner,1);
    assert(reply_page==1 && presentations==shown+1);
    muse_display_reply_page(owner,1);
    assert(presentations==shown+1);
    muse_display_reply_page(owner,2);
    assert(presentations==shown+1);
    pairing_confirmation=true;
    muse_display_reply_page(owner,0);
    assert(reply_page==1);
    pairing_confirmation=false;
    scene_generation++; // A newer explicit screen command owns the display.
    muse_display_reply_page(owner,0);
    assert(reply_page==1 && presentations==shown+1);
    assert(!muse_display_reply_breaks(owner,value.c_str(),ends));
    assert(!muse_display_reply_breaks(0,value.c_str(),ends));
    value=std::string(850,'A');
    owner=muse_display_reply(value.c_str());
    assert(owner && reply_pages==2 && reply_ends[0]==720 && reply_ends[1]==850);
    value=std::string(12,'\n')+"\u4e00\U0001f600A";
    owner=muse_display_reply(value.c_str());
    assert(owner && reply_pages==2 && reply_ends[0]==12 && reply_ends[1]==value.size());
    assert(muse_display_reply_breaks(owner,value.c_str(),ends)==2);
    assert(!muse_display_reply_breaks(owner,"different",ends));
    puts("REPLY_PAGING_PASS");
}
'''
        self.assertIn('REPLY_PAGING_PASS', self.run_native(source).stdout)

    def test_service_pages_never_cross_renderer_byte_boundaries(self):
        first = '\u7b2c\u4e00\u884c\uff0c\u5148\u8d70\u8def\u3002\n'
        second = '\u7b2c\u4e8c\u9875\u2014\u2014\u518d\u4f11\u606f\u3002'
        parts = paged_speech_segments(first + second, [len(first.encode())])
        self.assertTrue(all(page in (0, 1) for _, page in parts))
        self.assertEqual(''.join(part for part, page in parts if page == 0), first.strip())
        self.assertEqual(''.join(part for part, page in parts if page == 1), second)
        for invalid in ([1], [99999], [-1], [3, 3], [6, 3], [True], '3'):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                paged_speech_segments(first + second, invalid)


if __name__ == '__main__':
    unittest.main()
