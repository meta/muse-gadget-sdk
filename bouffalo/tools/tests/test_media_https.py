"""Exercise the firmware URL parser and TTS origin checks on the host."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from validate_control_encoding import extract

HTTP = Path(__file__).resolve().parents[2] / 'port/muse_http.cpp'


class MediaHttpsTests(unittest.TestCase):
    def test_downloads_require_https_and_tts_origin_includes_port(self):
        url_type = re.search(r'struct ApiUrl \{[^}]+\};', HTTP.read_text()).group()
        source = r'''
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <strings.h>
''' + url_type + '\n' + '\n'.join(extract(HTTP, name) for name in
                                  ('api_url', 'muse_media_https_url',
                                   'same_origin', 'muse_media_same_origin')) + r'''
int main()
{
    assert(muse_media_https_url("https://tts.example.net/audio.wav"));
    assert(!muse_media_https_url("http://tts.example.net/audio.wav"));
    assert(!muse_media_https_url("//tts.example.net/audio.wav"));
    assert(!muse_media_https_url("https://tts.example.net:65536/"));
    assert(!muse_media_https_url("https://tts.example.net@other.example.net/"));
    assert(!muse_media_https_url("https://tts.example.net/\r\nHost: other.example.net"));
    const char *base = "https://tts.example.net/tts";
    assert(muse_media_same_origin(base, "https://TTS.example.net:443/audio.wav"));
    assert(!muse_media_same_origin(base, "https://tts.example.net:444/audio.wav"));
    assert(!muse_media_same_origin(base, "https://other.example.net/audio.wav"));
    assert(!muse_media_same_origin(base, "http://tts.example.net/audio.wav"));
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'https.cpp'
            binary = path.with_suffix('')
            path.write_text(source)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Werror',
                            str(path), '-o', str(binary)], check=True)
            subprocess.run([binary], check=True)


if __name__ == '__main__':
    unittest.main()
