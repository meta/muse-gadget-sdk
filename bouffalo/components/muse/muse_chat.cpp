/* Muse voice-note protocol follows esp32/components/muse/muse_chat_session.cpp.
 * Requests share the authenticated Noise session with link-control; only
 * the session task touches its cryptographic state and socket. */
#include "muse_chat_transport.h"
#include "muse_voice_wav.h"
#include "muse_display.h"
#include "muse_platform.h"
#include "muse_tts.h"
#include "muse_input.h"
#include "task.h"
#include "mbedtls/base64.h"
#include "mm.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
using namespace musegadgets::noise::core;
struct Note {
    int16_t *pcm;
    size_t samples, length;
    uint32_t session;
};
static std::atomic<Note *> pending{nullptr};
static std::atomic<bool> busy{false}, cancelled{false};
static const char *phase = "idle", *error = "";
static uint32_t generation;
static std::atomic<uint32_t> capture_epoch{0};
static uint32_t display_scene;
/* Stream 1 is link-control and stream 2 the Home Link tunnel. */
static constexpr int64_t kFirstVoiceStream = 3;
static int64_t next_stream = kFirstVoiceStream, subscription, chat, started, last_content;
static bool subscription_ready, head_sent, acked;
static Note *note;
static size_t sent, line_used, ack_used;
static char *line;
static char ack_json[4096] __attribute__((section(".psram_noinit"), aligned(64)));
static char user_ids[2][80];
struct Message {
    char id[80], parent[80], text[2049];
    uint32_t first_row, reply_scene;
    uint64_t first_seq;
    bool done, said, shown, has_head;
};
static Message messages[8] __attribute__((section(".psram_noinit"), aligned(64)));
static unsigned message_count;
static Message *displayed_message;
static char transcript_buffer[2049] __attribute__((section(".psram_noinit"), aligned(64)));
static char reply[2049] __attribute__((section(".psram_noinit"), aligned(64)));
static uint32_t subscription_bytes, subscription_rows, event_rows, matched_rows;
static char last_user_echo[80];
static uint32_t last_user_row, user_echo_row;
static uint64_t last_user_seq, user_echo_seq;
static bool parentless_blocked;
static uint8_t wav_chunk[3072] __attribute__((section(".psram_noinit"), aligned(64)));
static char encoded[4112] __attribute__((section(".psram_noinit"), aligned(64)));
static const char head[] =
    "{\"message\":\"\",\"output_modality\":\"text\",\"items\":[{\"type\":\"file\",\"mime_type\":"
    "\"audio/wav\",\"filename\":\"voice_note.wav\",\"data_base64\":\"";
static const char tail[] = "\"}]}";
extern "C" void muse_voice_init(void)
{
    /* Called before media workers or cloud callbacks can read these buffers. */
    memset(ack_json, 0, sizeof(ack_json));
    memset(reply, 0, sizeof(reply));
}
static const char *string(cJSON *obj, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, key));
}
static void copy(char *out, size_t cap, const char *text)
{
    if (!text)
        text = "";
    size_t n = strlen(text);
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)text[n] & 0xc0) == 0x80)
            n--;
    }
    memcpy(out, text, n);
    out[n] = 0;
}
static void drop_note(Note *n)
{
    if (n) {
        if (n->pcm) {
            memset(n->pcm, 0, n->samples * sizeof(*n->pcm));
            free(n->pcm);
        }
        free(n);
    }
}
extern "C" bool muse_voice_busy(void)
{
    return busy.load();
}
extern "C" uint32_t muse_voice_capture_epoch(void)
{
    return capture_epoch.load();
}
extern "C" bool muse_voice_submit_pcm(int16_t *pcm, size_t count, uint32_t session,
                                      uint32_t scene, uint32_t epoch)
{
    if (!pcm || count < 2400 || count > 120000)
        return false;
    Note *n = (Note *)malloc(sizeof(*n));
    if (!n)
        return false;
    n->pcm = pcm;
    n->samples = count;
    n->length = 44 + count * 4;
    n->session = session;
    taskENTER_CRITICAL();
    bool expected = false;
    bool accepted = epoch == capture_epoch.load() && muse_noise_connected && muse_noise_session_current(session) &&
                    busy.compare_exchange_strong(expected, true);
    if (accepted) {
        cancelled = false;
        display_scene = scene;
        pending.store(n);
    }
    taskEXIT_CRITICAL();
    if (!accepted) {
        free(n);
        return false;
    }
    printf("MUSE VOICE_NOTE_QUEUED bytes=%u rate=16000 pcm_bytes=%u psram_free=%u\r\n",
           (unsigned)(44 + count * 4), (unsigned)(count * sizeof(*pcm)),
           (unsigned)kfree_size(MM_HEAP_PSRAM_0));
    return true;
}
extern "C" void muse_voice_cancel(void)
{
    taskENTER_CRITICAL();
    ++capture_epoch;
    cancelled = true;
    taskEXIT_CRITICAL();
}
extern "C" cJSON *muse_voice_status(void)
{
    cJSON *r = cJSON_CreateObject();
    if (!r)
        return nullptr;
    taskENTER_CRITICAL();
    const char *p = phase, *e = error;
    size_t bytes = sent;
    taskEXIT_CRITICAL();
    cJSON_AddBoolToObject(r, "busy", busy);
    cJSON_AddStringToObject(r, "phase", p);
    cJSON_AddStringToObject(r, "last_error", e);
    cJSON_AddNumberToObject(r, "uploaded_wav_bytes", bytes);
    cJSON_AddNumberToObject(r, "subscription_bytes", subscription_bytes);
    cJSON_AddNumberToObject(r, "subscription_rows", subscription_rows);
    cJSON_AddNumberToObject(r, "event_rows", event_rows);
    cJSON_AddNumberToObject(r, "matched_rows", matched_rows);
    char *text = (char *)kmalloc(sizeof(reply), MM_FLAG_HEAP_PSRAM_0);
    if (text) {
        taskENTER_CRITICAL();
        memcpy(text, reply, sizeof(reply));
        taskEXIT_CRITICAL();
        cJSON_AddStringToObject(r, "reply_text", text);
        memset(text, 0, sizeof(reply));
        free(text);
    }
    cJSON *tts = muse_tts_status();
    cJSON_AddBoolToObject(r, "spoken_reply",
                          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(tts, "configured")) &&
                              cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(tts, "automatic")));
    cJSON_AddItemToObject(r, "tts", tts);
    cJSON_AddItemToObject(r, "ptt", muse_input_status());
    cJSON_AddBoolToObject(r, "wake_word", false);
    return r;
}
static uint32_t fingerprint(const char *s)
{
    uint32_t value = 2166136261U;
    if (!s)
        return 0;
    for (; *s; s++)
        value = (value ^ (unsigned char)*s) * 16777619U;
    return value;
}
static bool body(MuseVoiceIo &io, int64_t stream, const void *data, size_t length, bool end)
{
    BodyChunkView b{ConstByteSpan((const uint8_t *)data, length), end};
    return io.session
               .StartOutboundBodyChunk(ServiceType::Daemon, stream, b, io.service, io.envelope)
               .ok() &&
           io.flush(io.context);
}
static int64_t request(MuseVoiceIo &io, const char *path, const char *data, bool end,
                       const char *accept)
{
    char rid[48];
    uint32_t random;
    esp_fill_random(&random, sizeof(random));
    snprintf(rid, sizeof(rid), "bl618dg-%08x-%u", (unsigned)random, (unsigned)next_stream);
    HeaderView h[4] = {{"x-request-id", rid},
                       {"x-app-id", "hatch-web"},
                       {"Content-Type", "application/json"},
                       {"accept", accept ? accept : "application/json"}};
    ApplicationRequestView r;
    r.verb = "POST";
    r.path = path;
    r.headers = Span<const HeaderView>(h, 4);
    r.body = ConstByteSpan((const uint8_t *)data, data ? strlen(data) : 0);
    r.end_body = end;
    int64_t id = next_stream++;
    if (!io.session
             .StartOutboundApplicationRequest(ServiceType::Daemon, id, r, io.service, io.envelope)
             .ok() ||
        !io.flush(io.context))
        return 0;
    return id;
}
static bool reset(MuseVoiceIo &io, int64_t id)
{
    if (!id)
        return true;
    ResetView r{ResetCode::Cancelled, "voice turn ended"};
    return io.session.StartOutboundReset(ServiceType::Daemon, id, r, io.service, io.envelope)
               .ok() &&
           io.flush(io.context);
}
static void fail(const char *reason)
{
    error = reason;
    phase = "closing";
    printf("MUSE VOICE_FAILED category=%s\r\n", reason);
    if (display_scene)
        muse_display_audio_caption(!strcmp(reason, "cancelled") ? "Voice cancelled" : "Voice request failed",
                                   display_scene, 2000, false);
}
static bool belongs(const Message &m)
{
    if (!acked)
        return false;
    const char *parent = m.parent;
    for (unsigned depth = 0; depth < message_count && *parent; depth++) {
        if (!strcmp(parent, user_ids[0]) || (*user_ids[1] && !strcmp(parent, user_ids[1])))
            return true;
        const char *next = NULL;
        for (unsigned i = 0; i < message_count; i++)
            if (!strcmp(parent, messages[i].id)) {
                next = messages[i].parent;
                break;
            }
        if (!next)
            return false;
        parent = next;
    }
    return false;
}
static void show_reply(Message &m)
{
    if (cancelled || !m.done || !belongs(m))
        return;
    if (!*m.text) {
        if (displayed_message == &m) {
            if (m.said)
                muse_tts_cancel();
            m.said = false;
            displayed_message = nullptr;
            for (unsigned i = message_count; i > 0; i--) {
                Message &previous = messages[i - 1];
                if (previous.shown && previous.done && *previous.text && belongs(previous)) {
                    displayed_message = &previous;
                    break;
                }
            }
            taskENTER_CRITICAL();
            copy(reply, sizeof(reply), displayed_message ? displayed_message->text : "");
            taskEXIT_CRITICAL();
            uint32_t scene = muse_display_reply(reply);
            if (displayed_message)
                displayed_message->reply_scene = scene;
        }
        return;
    }
    if (!m.shown) {
        taskENTER_CRITICAL();
        copy(reply, sizeof(reply), m.text);
        taskEXIT_CRITICAL();
        last_content = esp_timer_get_time();
        m.reply_scene = muse_display_reply(reply);
        printf("MUSE VOICE_REPLY chars=%u\r\n", (unsigned)strlen(reply));
        m.shown = true;
        displayed_message = &m;
    }
    if (!m.said && muse_tts_enqueue_display(m.text, true, m.reply_scene))
        m.said = true;
}
static uint64_t event_sequence(cJSON *root)
{
    cJSON *seq = cJSON_GetObjectItemCaseSensitive(root, "seq");
    if (!cJSON_IsNumber(seq) || seq->valuedouble < 1 || seq->valuedouble > 9007199254740991.0)
        return 0;
    uint64_t value = (uint64_t)seq->valuedouble;
    return (double)value == seq->valuedouble ? value : 0;
}
static void bind_parentless(Message &m)
{
    /* The official SDK accepts parentless replies. Anchor this fallback to
     * our acknowledged user-message echo, and close it on another user's
     * message. Cached history and explicit foreign parents remain excluded. */
    if (!acked || !user_echo_row || parentless_blocked || *m.parent || !m.has_head ||
        m.first_row <= user_echo_row)
        return;
    if (user_echo_seq && m.first_seq && m.first_seq <= user_echo_seq)
        return;
    copy(m.parent, sizeof(m.parent), user_ids[0]);
    printf("MUSE VOICE_PARENTLESS_BOUND after_user_echo=1\r\n");
}
/* The transcript row and live events use the same assistant message key. */
static const char *reply_key(const char *id)
{
    static const char prefix[] = "assistant-msg-";
    if (id && !strncmp(id, prefix, sizeof(prefix) - 1))
        id += sizeof(prefix) - 1;
    return id && *id ? id : nullptr;
}

/* Follow protocols/test-vectors/reply-text-v1.json: only the message's own
 * assistant row contributes public text, and its last occurrence wins. */
static const char *transcript_text(cJSON *transcript, const char *id)
{
    if (cJSON_IsString(transcript))
        return transcript->valuestring;
    cJSON *rows = cJSON_GetObjectItemCaseSensitive(transcript, "messages");
    if (!cJSON_IsArray(rows))
        return nullptr;
    cJSON *row, *match = nullptr;
    cJSON_ArrayForEach(row, rows)
    {
        const char *role = string(row, "role"), *key = reply_key(string(row, "id"));
        if (role && !strcmp(role, "assistant") && key && !strcmp(key, id))
            match = row;
    }
    if (!match)
        return nullptr;
    cJSON *content = cJSON_GetObjectItemCaseSensitive(match, "content");
    if (!cJSON_IsArray(content))
        return nullptr;
    size_t used = 0;
    transcript_buffer[0] = 0;
    cJSON *part;
    cJSON_ArrayForEach(part, content)
    {
        const char *type = string(part, "type"), *text = string(part, "text"),
                   *recipient = string(part, "recipient");
        if (!type || strcmp(type, "text") || !text || !*text ||
            (recipient && !strcasecmp(recipient, "commentary")))
            continue;
        if (used && used + 1 < sizeof(transcript_buffer))
            transcript_buffer[used++] = '\n';
        copy(transcript_buffer + used, sizeof(transcript_buffer) - used, text);
        used += strlen(transcript_buffer + used);
        if (used + 1 >= sizeof(transcript_buffer))
            break;
    }
    return transcript_buffer;
}

static const char *final_reply_text(cJSON *payload, const char *id)
{
    const char *text = string(payload, "display_text");
    if (text)
        return text;
    text = transcript_text(cJSON_GetObjectItemCaseSensitive(payload, "transcript"), id);
    if (text)
        return text;
    text = string(payload, "content");
    return text && *text ? text : nullptr;
}

static void event_line(void)
{
    const char *json = line;
    if (!strncmp(json, "data: ", 6))
        json += 6;
    cJSON *root = muse_json_depth_valid(json) ? cJSON_Parse(json) : nullptr;
    if (!root) {
        printf("MUSE VOICE_ROW_UNPARSED bytes=%u\r\n", (unsigned)strlen(line));
        return;
    }
    subscription_rows++;
    const char *type = string(root, "type"), *event = string(root, "event");
    if (!event)
        event = string(root, "event_name");
    cJSON *payload = cJSON_GetObjectItemCaseSensitive(root, "payload");
    if (!cJSON_IsObject(payload))
        payload = root;
    if (!type || strcmp(type, "event") || !event || !chat ||
        (strcmp(phase, "uploading") && strcmp(phase, "waiting_reply"))) {
        cJSON_Delete(root);
        return;
    }
    bool start = !strcmp(event, "delta.message_start"),
         append = !strcmp(event, "delta.text_append"), done = !strcmp(event, "delta.message_done"),
         full = !strcmp(event, "message.assistant");
    event_rows++;
    const char *diagnostic_name = start                            ? "delta.message_start"
                                  : append                         ? "delta.text_append"
                                  : done                           ? "delta.message_done"
                                  : full                           ? "message.assistant"
                                  : !strcmp(event, "message.user") ? "message.user"
                                  : !strcmp(event, "agent.status") ? "agent.status"
                                                                   : "other";
    const char *di = string(payload, "message_id");
    if (!di)
        di = string(payload, "id");
    const char *dp = string(payload, "reply_to_message_id");
    if (!dp || !*dp)
        dp = string(payload, "parent_message_id");
    printf("MUSE VOICE_EVENT kind=%s id_hash=%08x parent_hash=%08x acked=%u\r\n", diagnostic_name,
           (unsigned)fingerprint(di), (unsigned)fingerprint(dp), acked ? 1U : 0U);
    if (!strcmp(event, "message.user")) {
        const char *id = di;
        if (!id)
            id = string(root, "message_id");
        uint64_t seq = event_sequence(root);
        if (id && *id && strlen(id) < 80) {
            copy(last_user_echo, sizeof(last_user_echo), id);
            last_user_row = subscription_rows;
            last_user_seq = seq;
            if (acked && !strcmp(id, user_ids[0]) && !user_echo_row) {
                user_echo_row = last_user_row;
                user_echo_seq = seq;
            } else if (acked && user_echo_row && strcmp(id, user_ids[0]) &&
                       (!seq || !user_echo_seq || seq > user_echo_seq))
                parentless_blocked = true;
        }
        cJSON_Delete(root);
        return;
    }
    if (!start && !append && !done && !full) {
        cJSON_Delete(root);
        return;
    }
    const char *id = string(payload, "message_id");
    if (!id)
        id = string(root, "message_id");
    if (!id)
        id = string(payload, "id");
    const char *parent = string(payload, "reply_to_message_id");
    if (!parent || !*parent)
        parent = string(payload, "parent_message_id");
    if (!parent || !*parent)
        parent = string(root, "reply_to_message_id");
    if (!parent || !*parent)
        parent = string(root, "parent_message_id");
    id = reply_key(id);
    parent = reply_key(parent);
    if (!id || strlen(id) >= 80 || (parent && strlen(parent) >= 80)) {
        cJSON_Delete(root);
        return;
    }
    Message *m = nullptr;
    for (unsigned i = 0; i < message_count; i++)
        if (!strcmp(id, messages[i].id))
            m = &messages[i];
    if (!m && parent && !strcmp(parent, id)) {
        cJSON_Delete(root);
        return;
    }
    if (!m) {
        if (message_count < 8)
            m = &messages[message_count++];
        else
            for (unsigned i = 0; i < message_count; i++)
                if (!belongs(messages[i])) {
                    m = &messages[i];
                    break;
                }
        if (m) {
            memset(m, 0, sizeof(*m));
            copy(m->id, sizeof(m->id), id);
            m->first_row = subscription_rows;
            m->first_seq = event_sequence(root);
        }
    }
    /* Delta envelopes can name their containing message itself as parent;
     * that is not a reply link and must not replace our causal association. */
    if (m && parent && *parent && strcmp(parent, id))
        copy(m->parent, sizeof(m->parent), parent);
    if (!m) {
        cJSON_Delete(root);
        return;
    }
    if (start || full)
        m->has_head = true;
    bind_parentless(*m);
    if (append && !m->done) {
        const char *text = string(payload, "text");
        if (text) {
            size_t n = strlen(m->text);
            copy(m->text + n, sizeof(m->text) - n, text);
        }
    }
    if (done || full) {
        cJSON *ready = cJSON_GetObjectItemCaseSensitive(payload, "display_text_ready");
        if (full ? !cJSON_IsFalse(ready) : !m->done) {
            const char *text = final_reply_text(payload, m->id);
            if (text && strcmp(m->text, text)) {
                m->shown = false;
                copy(m->text, sizeof(m->text), text);
            }
            m->done = true;
            show_reply(*m);
        }
    }
    if (belongs(*m)) {
        matched_rows++;
        last_content = esp_timer_get_time();
    }
    /* A parent's correlation can arrive after an already complete child. */
    for (unsigned i = 0; i < message_count; i++)
        if (messages + i != m && !messages[i].said)
            show_reply(messages[i]);
    cJSON_Delete(root);
}
static void receive_subscription(ConstByteSpan bytes)
{
    subscription_bytes += bytes.size();
    for (size_t i = 0; i < bytes.size(); i++) {
        char c = (char)bytes[i];
        if (c == '\n') {
            line[line_used] = 0;
            event_line();
            line_used = 0;
        } else if (line_used < 65536)
            line[line_used++] = c;
        else {
            fail("reply_line_too_large");
            return;
        }
    }
}
static void acknowledge(void)
{
    ack_json[ack_used] = 0;
    cJSON *root = muse_json_depth_valid(ack_json) ? cJSON_Parse(ack_json) : nullptr;
    cJSON *result = cJSON_GetObjectItemCaseSensitive(root, "result"),
          *obj = cJSON_IsObject(result) ? result : root;
    const char *id = string(obj, "message_id"), *parent = string(obj, "reply_to_message_id");
    if (!id || !*id || strlen(id) >= 80 || (parent && strlen(parent) >= 80)) {
        cJSON_Delete(root);
        fail("chat_ack_invalid");
        return;
    }
    copy(user_ids[0], sizeof(user_ids[0]), id);
    copy(user_ids[1], sizeof(user_ids[1]), parent);
    acked = true;
    cJSON_Delete(root);
    if (*last_user_echo && !strcmp(last_user_echo, user_ids[0]) && !user_echo_row) {
        user_echo_row = last_user_row;
        user_echo_seq = last_user_seq;
    }
    for (unsigned i = 0; i < message_count; i++)
        bind_parentless(messages[i]);
    printf("MUSE VOICE_NOTE_ACCEPTED user_hash=%08x parent_hash=%08x\r\n",
           (unsigned)fingerprint(user_ids[0]), (unsigned)fingerprint(user_ids[1]));
    for (unsigned i = 0; i < message_count; i++)
        show_reply(messages[i]);
}
static bool replies_complete(void)
{
    bool complete = false;
    for (unsigned i = 0; i < message_count; i++) {
        if (!belongs(messages[i]))
            continue;
        if (!messages[i].done)
            return false;
        complete = true;
    }
    return complete;
}
void muse_voice_frame(const ServiceFrameView &f)
{
    if (!busy || f.stream_id < kFirstVoiceStream || (f.stream_id != subscription && f.stream_id != chat))
        return;
    ConstByteSpan bytes;
    bool end = false;
    if (f.kind == ServiceFrameKind::Response) {
        printf("MUSE VOICE_HTTP_STATUS stream=%s status=%d\r\n",
               f.stream_id == subscription ? "subscribe" : "chat", f.response.status);
        if (f.response.status < 200 || f.response.status >= 300) {
            fail("voice_http_rejected");
            return;
        }
        if (f.stream_id == subscription)
            subscription_ready = true;
        bytes = f.response.body;
        end = f.response.end_body;
    } else if (f.kind == ServiceFrameKind::BodyChunk) {
        bytes = f.body_chunk.data;
        end = f.body_chunk.end_body;
    } else if (f.kind == ServiceFrameKind::Reset) {
        fail("voice_stream_reset");
        return;
    } else
        return;
    if (f.stream_id == subscription) {
        receive_subscription(bytes);
        if (end && strcmp(phase, "closing")) {
            if (line_used) {
                line[line_used] = 0;
                event_line();
                line_used = 0;
            }
            if (replies_complete()) {
                phase = "closing";
                error = "";
            } else
                fail("subscription_ended");
        }
    } else {
        if (bytes.size() > sizeof(ack_json) - 1 - ack_used) {
            fail("chat_ack_too_large");
            return;
        }
        if (bytes.size())
            memcpy(ack_json + ack_used, bytes.data(), bytes.size());
        ack_used += bytes.size();
        if (end && !acked)
            acknowledge();
    }
}
bool muse_voice_tick(MuseVoiceIo &io, uint32_t session)
{
    if (!busy)
        return true;
    if (cancelled && strcmp(phase, "closing"))
        fail("cancelled");
    if (!note && !subscription && strcmp(phase, "closing")) {
        note = pending.exchange(nullptr);
        if (!note)
            return true;
        if (cancelled) {
            fail("cancelled");
        } else if (note->session && note->session != session) {
            fail("session_changed");
        } else {
            generation = session;
            sent = line_used = ack_used = message_count = 0;
            subscription_bytes = subscription_rows = event_rows = matched_rows = 0;
            reply[0] = 0;
            displayed_message = nullptr;
            memset(user_ids, 0, sizeof(user_ids));
            memset(messages, 0, sizeof(messages));
            acked = head_sent = subscription_ready = false;
            error = "";
            phase = "subscribing";
            last_user_echo[0] = 0;
            last_user_row = user_echo_row = 0;
            last_user_seq = user_echo_seq = 0;
            parentless_blocked = false;
            started = last_content = esp_timer_get_time();
            line = (char *)kmalloc(65537, MM_FLAG_HEAP_PSRAM_0);
            if (!line)
                fail("out_of_memory");
            else if (!(subscription =
                           request(io, "/chat/subscribe", "{}", true, "application/x-ndjson")))
                return false;
        }
    }
    if (!strcmp(phase, "subscribing") && subscription_ready) {
        chat = request(io, "/chat/stream", nullptr, false, nullptr);
        if (!chat)
            return false;
        phase = "uploading";
    }
    if (!strcmp(phase, "uploading")) {
        if (!head_sent) {
            if (!body(io, chat, head, sizeof(head) - 1, false))
                return false;
            head_sent = true;
        }
        for (unsigned part = 0; part < 4 && note && !cancelled; part++) {
            size_t n = note->length - sent;
            if (n > 3072)
                n = 3072;
            size_t out = 0;
            if (muse_voice_wav_read(note->pcm, note->samples, sent, wav_chunk, n) != n ||
                mbedtls_base64_encode((uint8_t *)encoded, sizeof(encoded), &out, wav_chunk, n)) {
                fail("base64_failed");
                break;
            }
            bool last = sent + n == note->length;
            if (last) {
                memcpy(encoded + out, tail, sizeof(tail) - 1);
                out += sizeof(tail) - 1;
            }
            if (!body(io, chat, encoded, out, last))
                return false;
            sent += n;
            if (last) {
                drop_note(note);
                note = nullptr;
                phase = "waiting_reply";
                last_content = esp_timer_get_time();
                printf("MUSE VOICE_NOTE_UPLOADED bytes=%u\r\n", (unsigned)sent);
            }
        }
    }
    int64_t now = esp_timer_get_time();
    if (!strcmp(phase, "subscribing") && now - started > 20000000)
        fail("subscribe_timeout");
    if (strcmp(phase, "closing") && now - started > 180000000)
        fail("voice_reply_timeout");
    if (!strcmp(phase, "waiting_reply")) {
        for (unsigned i = 0; i < message_count; i++)
            if (!messages[i].said)
                show_reply(messages[i]);
        if (now - last_content > 3000000 && replies_complete()) {
            phase = "closing";
            error = "";
        }
    }
    if (!strcmp(phase, "closing")) {
        bool ok = reset(io, chat) && reset(io, subscription);
        chat = subscription = 0;
        drop_note(note);
        note = nullptr;
        drop_note(pending.exchange(nullptr));
        free(line);
        line = nullptr;
        phase = *error ? !strcmp(error, "cancelled") ? "cancelled" : "failed" : "complete";
        busy = false;
        printf("MUSE VOICE_TURN_DONE phase=%s\r\n", phase);
        return ok;
    }
    return true;
}
void muse_voice_disconnected(uint32_t session)
{
    if (busy) {
        if (display_scene)
            muse_display_audio_caption("Muse disconnected", display_scene, 2000, false);
        drop_note(note);
        note = nullptr;
        drop_note(pending.exchange(nullptr));
        free(line);
        line = nullptr;
        busy = false;
        phase = "failed";
        error = "connection_closed";
    }
    chat = subscription = 0;
    next_stream = kFirstVoiceStream;
    generation = 0;
}
