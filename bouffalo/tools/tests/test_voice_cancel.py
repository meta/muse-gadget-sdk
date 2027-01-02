"""Exercise the production PCM handoff with a fake session and allocator."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from validate_control_encoding import extract

ROOT = Path(__file__).resolve().parents[2]


class VoiceCancelTests(unittest.TestCase):
    def test_cancel_before_publish_and_while_pending(self):
        media = ROOT / 'components/muse'
        chat = media / 'muse_chat.cpp'
        source = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#define taskENTER_CRITICAL()
#define taskEXIT_CRITICAL()
#define MM_HEAP_PSRAM_0 0
static size_t kfree_size(int) { return 0; }
struct Note { int16_t *pcm; size_t samples, length; uint32_t session; };
static std::atomic<Note *> pending{nullptr};
static std::atomic<bool> busy{false}, cancelled{false};
static std::atomic<uint32_t> capture_epoch{0};
static uint32_t display_scene;
static bool muse_voice_busy() { return busy; }
static bool muse_noise_connected = true;
static bool muse_noise_session_current(uint32_t id) { return id == 1; }
''' + '\n'.join(extract(chat, name) for name in (
            'muse_voice_capture_epoch', 'muse_voice_cancel', 'muse_voice_submit_pcm'
        )) + r'''
namespace audio {
struct audio_job_t { unsigned kind, seconds; uint32_t voice_session, capture_epoch; };
static bool ready = true, busy, voice_capture_job, cancel_job, end_record;
static bool pairing_pending;
static uint32_t input_epoch, samples_recorded;
static int jobs;
static audio_job_t *queued;
static constexpr int RECORD = 1, pdTRUE = 1;
static uint32_t muse_noise_session_id() { return 1; }
static audio_job_t *allocate_job() { return static_cast<audio_job_t *>(malloc(sizeof(audio_job_t))); }
static int xQueueSend(int, audio_job_t **job, int) { queued = *job; return pdTRUE; }
''' + extract(media / 'muse_input.c', 'muse_input_capture_allowed') + '\n' + extract(
            media / 'muse_audio.c', 'muse_audio_record_start') + r'''
}
int main()
{
    int16_t snapshot[2400] = {};
    uint32_t epoch = muse_voice_capture_epoch();
    // Cancellation arrived while copying the microphone buffer.
    muse_voice_cancel();
    assert(!muse_voice_submit_pcm(snapshot, 2400, 1, 0, epoch));
    assert(!busy && !pending);

    // The next physical press gets a fresh epoch and can publish.
    epoch = muse_voice_capture_epoch();
    assert(muse_voice_submit_pcm(snapshot, 2400, 1, 0, epoch));
    assert(busy && pending && !cancelled);

    // Cancel after publication and before the session worker takes the note.
    muse_voice_cancel();
    assert(cancelled && pending);
    assert(!muse_voice_submit_pcm(snapshot, 2400, 1, 0, epoch));
    free(pending.exchange(nullptr));
    busy = false;

    // The local press cancels previous work, then starts capture in the new
    // voice epoch. The same input epoch is invalidated by a subsequent cancel.
    audio::input_epoch = 1;
    muse_voice_cancel();
    assert(audio::muse_audio_record_start(1));
    assert(audio::queued && audio::queued->capture_epoch == muse_voice_capture_epoch());
    free(audio::queued);
    audio::busy = false;
    audio::input_epoch = 2;
    assert(!audio::muse_audio_record_start(1));
    audio::pairing_pending = true;
    assert(!audio::muse_audio_record_start(2));
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'cancel.cpp'
            binary = path.with_suffix('')
            path.write_text(source)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Werror',
                            str(path), '-o', str(binary)], check=True)
            subprocess.run([binary], check=True, capture_output=True)


if __name__ == '__main__':
    unittest.main()
