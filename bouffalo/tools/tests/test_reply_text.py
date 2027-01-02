"""Replay the official reply-text-v1 vectors through the firmware event handler."""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_paths import BOUFFALO_SDK_ROOT, MUSE_SDK_ROOT, ROOT
from validate_control_encoding import extract


class ReplyTextTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory()
        work = Path(cls.directory.name)
        chat = ROOT / 'components/muse/muse_chat.cpp'
        message = re.search(r'struct Message \{.*?\n\};', chat.read_text(), re.S).group()
        functions = '\n'.join(extract(chat, name) for name in (
            'string', 'copy', 'fingerprint', 'belongs', 'show_reply', 'event_sequence',
            'bind_parentless', 'reply_key', 'transcript_text', 'final_reply_text',
            'event_line', 'replies_complete'))
        source = r'''
#include "cJSON.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
@MESSAGE@
static Message messages[8];
static Message *displayed_message;
static unsigned message_count;
static char reply[2049], transcript_buffer[2049], user_ids[2][80] = {"note", ""};
static uint32_t subscription_rows = 1, event_rows, matched_rows;
static char last_user_echo[80];
static uint32_t last_user_row, user_echo_row = 1;
static uint64_t last_user_seq, user_echo_seq;
static bool cancelled, parentless_blocked, acked = true;
static const char *phase = "waiting_reply";
static int64_t chat = 3, last_content;
static char *line;
static char display[2049];
static unsigned scene;
static void taskENTER_CRITICAL() {}
static void taskEXIT_CRITICAL() {}
static int64_t esp_timer_get_time() { return 1; }
static bool muse_json_depth_valid(const char *) { return true; }
static uint32_t muse_display_reply(const char *text) {
    strcpy(display, text);
    return ++scene;
}
static bool muse_tts_enqueue_display(const char *, bool, uint32_t) { return true; }
static void muse_tts_cancel() {}
@FUNCTIONS@
int main(int argc, char **argv) {
    assert(argc == 2);
    cJSON *events = cJSON_Parse(argv[1]);
    assert(cJSON_IsArray(events));
    cJSON *event;
    cJSON_ArrayForEach(event, events) {
        cJSON_AddStringToObject(event, "type", "event");
        line = cJSON_PrintUnformatted(event);
        event_line();
        cJSON_free(line);
    }
    cJSON *result = cJSON_CreateObject();
    cJSON *replies = cJSON_AddArrayToObject(result, "replies");
    for (unsigned i = 0; i < message_count; i++) {
        if (belongs(messages[i])) {
            assert(messages[i].done);
            cJSON_AddItemToArray(replies, cJSON_CreateString(messages[i].text));
        }
    }
    cJSON_AddStringToObject(result, "display", display);
    cJSON_AddBoolToObject(result, "complete", replies_complete());
    char *json = cJSON_PrintUnformatted(result);
    printf("RESULT %s\n", json);
    cJSON_free(json);
    cJSON_Delete(result);
    cJSON_Delete(events);
}
'''.replace('@MESSAGE@', message).replace('@FUNCTIONS@', functions)
        (work / 'reply.cpp').write_text(source)
        cjson = BOUFFALO_SDK_ROOT / 'components/utils/cjson'
        subprocess.run(['cc', '-c', str(cjson / 'cJSON.c'), '-o', str(work / 'cjson.o')],
                       check=True)
        cls.binary = work / 'reply'
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I', str(cjson),
                        str(work / 'reply.cpp'), str(work / 'cjson.o'), '-o', str(cls.binary)],
                       check=True)

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def test_official_vectors(self):
        vectors = MUSE_SDK_ROOT / 'protocols/test-vectors/reply-text-v1.json'
        for case in json.loads(vectors.read_text())['cases']:
            with self.subTest(case=case['name']):
                output = subprocess.check_output([self.binary, json.dumps(case['events'])], text=True)
                result = json.loads(output.split('RESULT ', 1)[1])
                self.assertEqual(result['replies'], case['replies'])
                visible = [text for text in case['replies'] if text]
                self.assertEqual(result['display'], visible[-1] if visible else '')
                self.assertEqual(result['complete'], bool(case['replies']))


if __name__ == '__main__':
    unittest.main()
