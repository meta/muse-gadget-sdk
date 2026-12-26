#include "muse_target.h"
#include "muse_platform.h"
#include "muse_commands.h"
#include "muse_control.h"
#include "muse_media.h"
#include "muse_home_link.h"
#ifdef CONFIG_MUSE_MEDIA
#include "muse_chat_transport.h"
#endif
extern "C" {
#include "muse_cloud.h"
}
#include <xplat/noise/core/MbedtlsCryptoBackend.h>
#include <xplat/noise/core/ClientSession.h>
#include <xplat/noise/core/Transport.h>
#include <array>
#include <cstring>
#include <cstdio>
#include <cstdlib>
extern "C" {
#include "task.h"
#include "queue.h"
#include "cJSON.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/dns.h"
#include "lwip/inet.h"
#include "mbedtls/platform_util.h"
#include "noise_upgrade.h"
#include "mm.h"
}
using namespace musegadgets::noise::core;
static MbedtlsCryptoBackend backend;
static bool unhex(const char *s, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned x;
        if (sscanf(s + 2 * i, "%2x", &x) != 1)
            return false;
        out[i] = (uint8_t)x;
    }
    return true;
}
extern "C" int muse_noise_selftest(void)
{
    std::array<uint8_t, 32> expected{}, digest{}, priv{}, pub{}, shared{}, key{};
    std::array<uint8_t, 12> nonce{};
    std::array<uint8_t, 48> enc{};
    std::array<uint8_t, 32> dec{};
    unhex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", expected.data(), 32);
    if (!backend.Sha256(ConstByteSpan((const uint8_t *)"abc", 3), ByteSpan(digest)).ok() ||
        digest != expected)
        return -1;
    printf("MUSE KAT SHA256 PASS\r\n");
    unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", priv.data(), 32);
    unhex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", expected.data(), 32);
    auto st = backend.X25519PublicFromPrivate(ConstByteSpan(priv), ByteSpan(pub));
    if (!st.ok() || pub != expected) {
        printf("MUSE X25519_ERROR %s\r\n", st.str());
        return -2;
    }
    printf("MUSE KAT X25519 RFC7748 PASS\r\n");
    unhex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", pub.data(), 32);
    unhex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", expected.data(), 32);
    if (!backend.X25519Dh(ConstByteSpan(priv), ConstByteSpan(pub), ByteSpan(shared)).ok() ||
        shared != expected)
        return -3;
    pub.fill(0);
    if (backend.X25519Dh(ConstByteSpan(priv), ConstByteSpan(pub), ByteSpan(shared)).ok())
        return -4;
    printf("MUSE KAT X25519 DH/low-order rejection PASS\r\n");
    /* NIST AES-256-GCM vector: zero key, IV and 16-byte plaintext. */
    std::array<uint8_t, 16> zeros{};
    std::array<uint8_t, 32> kat{};
    unhex("cea7403d4d606b6e074ec5d3baf39d18d0d1c8a799996bf0265b98b5d48ab919", kat.data(), 32);
    if (!backend
             .Aes256GcmSeal(ConstByteSpan(key), ConstByteSpan(nonce), {}, ConstByteSpan(zeros),
                            ByteSpan(enc.data(), 32))
             .ok() ||
        memcmp(enc.data(), kat.data(), 32))
        return -5;
    if (!backend
             .Aes256GcmOpen(ConstByteSpan(key), ConstByteSpan(nonce), {},
                            ConstByteSpan(enc.data(), 32), ByteSpan(dec.data(), 16))
             .ok() ||
        memcmp(dec.data(), zeros.data(), 16))
        return -6;
    enc[31] ^= 1;
    if (backend
            .Aes256GcmOpen(ConstByteSpan(key), ConstByteSpan(nonce), {},
                           ConstByteSpan(enc.data(), 32), ByteSpan(dec.data(), 16))
            .ok())
        return -7;
    printf("MUSE KAT AES256GCM/tamper rejection PASS\r\n");
    /* RFC 5869 test case 1, total 42 bytes split across outputs. */
    uint8_t ikm[22], salt[13], info[10], okm[42], want[42];
    memset(ikm, 0x0b, sizeof(ikm));
    for (unsigned i = 0; i < 13; i++)
        salt[i] = i;
    for (unsigned i = 0; i < 10; i++)
        info[i] = 0xf0 + i;
    unhex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",
          want, 42);
    ByteSpan output[] = {ByteSpan(okm, 32)};
    if (!backend
             .HkdfSha256(ConstByteSpan(salt, 13), ConstByteSpan(ikm, 22), ConstByteSpan(info, 10),
                         Span<ByteSpan>(output, 1))
             .ok() ||
        memcmp(okm, want, 32))
        return -8;
    printf("MUSE KAT HKDF RFC5869 PASS\r\n");
    uint8_t rnd1[32], rnd2[32];
    if (!backend.Random(ByteSpan(rnd1, 32)).ok() || !backend.Random(ByteSpan(rnd2, 32)).ok() ||
        !memcmp(rnd1, rnd2, 32))
        return -9;
    mbedtls_platform_zeroize(priv.data(), 32);
    printf("MUSE TRNG/CTR_DRBG PASS\r\n");
    return 0;
}
extern "C" {
#include "mbedtls/ssl.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/x509_crt.h"
}
#include "muse_ca.h"
#include <strings.h>
#include <cerrno>
#if __has_include("private_ca.h")
#include "private_ca.h"
#endif
/* Wi-Fi sessions open link control and the tunnel on the VM's Gadget API;
 * voice requests stay on the daemon (official docs/product-integration.md). */
static constexpr ServiceType kGadgetService = ServiceType::Gadget;
volatile bool muse_noise_connected;
volatile bool muse_noise_active;
volatile bool muse_session_stop_requested;
static volatile uint32_t current_session;
#if defined(CONFIG_MUSE_MEDIA) || defined(CONFIG_MUSE_HOME_LINK)
#define MUSE_ASYNC_RESULTS 1
struct QueuedResult {
    cJSON *result;
    uint32_t session;
};
static QueueHandle_t result_queue;
#endif

#include "muse_connection.hpp"
static constexpr size_t kControlJsonMax = 8188;
struct Workspace {
    uint8_t wsout[ClientSession::kMaxOutboundWebSocketPayloadSize];
    /* cJSON's bounded printer needs a few extra bytes for size estimation. */
    uint8_t in[65536], frame[65536], service[65536], envelope[65536],
        control[4 + kControlJsonMax + 6];
};
static bool flush(ClientSession &session, Connection &socket, Workspace &w)
{
    while (session.HasOutboundWebSocketPayload()) {
        auto result = session.WriteNextOutboundWebSocketPayload(ByteSpan(w.wsout, sizeof(w.wsout)));
        if (!result.ok()) {
            printf("MUSE CONTROL_FRAME_ENCODE_FAILED status=%s\r\n", result.status().str());
            return false;
        }
        if (!socket.ws_send(w.wsout, result.size())) {
            printf("MUSE CONTROL_FRAME_SEND_FAILED bytes=%u\r\n", (unsigned)result.size());
            return false;
        }
    }
    return true;
}
static bool encode_control(Workspace &w, cJSON *json, size_t &encoded_size)
{
    encoded_size = 0;
    char *text = (char *)w.control + 4;
    if (!json || !cJSON_PrintPreallocated(json, text, sizeof(w.control) - 4, false)) {
        printf("MUSE CONTROL_JSON_ENCODE_FAILED capacity=%u\r\n", (unsigned)kControlJsonMax);
        return false;
    }
    size_t n = strlen(text);
    if (n > kControlJsonMax) {
        printf("MUSE CONTROL_JSON_TOO_LARGE bytes=%u\r\n", (unsigned)n);
        return false;
    }
    for (unsigned i = 0; i < 4; i++)
        w.control[i] = (n >> (i * 8)) & 255;
    encoded_size = n + 4;
    return true;
}
static bool send_encoded_control(ClientSession &session, Connection &socket, Workspace &w,
                                 size_t encoded_size)
{
    BodyChunkView chunk{ConstByteSpan(w.control, encoded_size), false};
    auto result = session.StartOutboundBodyChunk(kGadgetService, 1, chunk,
                                                 ByteSpan(w.service, sizeof(w.service)),
                                                 ByteSpan(w.envelope, sizeof(w.envelope)));
    if (!result.ok()) {
        printf("MUSE CONTROL_BODY_ENCODE_FAILED status=%s\r\n", result.status().str());
        return false;
    }
    return flush(session, socket, w);
}
static bool send_control(ClientSession &session, Connection &socket, Workspace &w, cJSON *json)
{
    size_t encoded_size = 0;
    return encode_control(w, json, encoded_size) &&
           send_encoded_control(session, socket, w, encoded_size);
}
#ifdef MUSE_ASYNC_RESULTS
static bool drain_results(ClientSession &session, Connection &socket, Workspace &w)
{
    QueuedResult queued;
    while (result_queue && xQueueReceive(result_queue, &queued, 0) == pdTRUE) {
        bool current = queued.session == current_session;
        bool ok = !current || send_control(session, socket, w, queued.result);
        cJSON_Delete(queued.result);
        if (!ok) {
            printf("MUSE ASYNC_RESULT_FAILED stage=send\r\n");
            return false;
        }
        if (current)
            printf("MUSE ASYNC_RESULT_SENT\r\n");
    }
    return true;
}
#endif
static cJSON *registration(void)
{
    cJSON *r = cJSON_CreateObject(), *params = cJSON_CreateObject(),
          *commands = muse_commands_schema();
    if (!r || !params || !commands) {
        cJSON_Delete(r);
        cJSON_Delete(params);
        cJSON_Delete(commands);
        return nullptr;
    }
    cJSON_AddStringToObject(r, "type", "req");
    cJSON_AddStringToObject(r, "id", MUSE_REGISTER_REQUEST_ID);
    cJSON_AddStringToObject(r, "method", "link.register");
    cJSON_AddItemToObject(r, "params", params);
    cJSON_AddStringToObject(params, "node_id", muse_node_id);
    cJSON_AddStringToObject(params, "display_name", muse_device_name);
    cJSON_AddStringToObject(params, "platform", MUSE_PLATFORM_NAME);
    cJSON_AddStringToObject(params, "version", MUSE_FIRMWARE_VERSION);
    /* protocols/DEVICE.md: device_family is always "gadget"; others are reserved for Muse devices.
     */
    cJSON_AddStringToObject(params, "device_family", "gadget");
    cJSON_AddStringToObject(params, "model_id", MUSE_MODEL_ID);
    cJSON_AddBoolToObject(params, "is_wakeup_supported", false);
    cJSON *metadata = cJSON_AddObjectToObject(params, "metadata");
    if (!metadata || !cJSON_AddStringToObject(metadata, "model_name", MUSE_MODEL_NAME)) {
        cJSON_Delete(r);
        cJSON_Delete(commands);
        return nullptr;
    }
    muse_media_register(commands);
#ifdef CONFIG_MUSE_HOME_LINK
    muse_discovery_register(commands);
#endif
    cJSON_AddItemToObject(params, "commands_v2", commands);
    return r;
}
static bool handle_control(ClientSession &session, Connection &socket, Workspace &w,
                           const uint8_t *data, size_t n, bool &heartbeat_registered)
{
    if (n > 8192)
        return false;
    char *text = (char *)malloc(n + 1);
    if (!text)
        return false;
    memcpy(text, data, n);
    text[n] = 0;
    cJSON *message = muse_json_parse(text);
    free(text);
    if (!message) {
        printf("MUSE CONTROL_JSON_REJECTED\r\n");
        return false;
    }
    cJSON *id = cJSON_GetObjectItemCaseSensitive(message, "id"),
          *method = cJSON_GetObjectItemCaseSensitive(message, "method");
    bool ok = true;
    muse_control_event_t event = muse_control_classify(message, MUSE_REGISTER_REQUEST_ID);
    if (event == MUSE_CONTROL_UNPAIRED) {
        muse_cloud_revoke();
        ok = false;
    } else if (event == MUSE_CONTROL_REJECTED) {
        printf("MUSE REGISTER_REJECTED\r\n");
        ok = false;
    } else if (event == MUSE_CONTROL_REGISTERED) {
        heartbeat_registered = muse_control_heartbeat_registered(message, MUSE_REGISTER_REQUEST_ID);
        muse_noise_connected = true;
        printf("MUSE LINK_REGISTERED heartbeat_eligible=%u\r\n", heartbeat_registered);
    } else if (cJSON_IsString(method) && !strcmp(method->valuestring, "link.invoke") &&
               cJSON_IsString(id)) {
        const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(message, "command");
        muse_health_t health{(uint64_t)(esp_timer_get_time() / 1000), (uint32_t)kfree_size(0),
                             muse_wifi_ready};
        cJSON *params = cJSON_GetObjectItemCaseSensitive(message, "params"), *result = nullptr;
        bool handled = false;
#ifdef CONFIG_MUSE_HOME_LINK
        if (cJSON_IsString(cmd) && !strcmp(cmd->valuestring, "device.discover")) {
            /* Queued: the discovery worker posts link.result later. */
            result = muse_discovery_command(params, id->valuestring, current_session);
            if (!result) {
                cJSON_Delete(message);
                return true;
            }
            handled = true;
        }
#endif
#ifdef CONFIG_MUSE_MEDIA
        if (!handled)
            handled =
                cJSON_IsString(cmd) && muse_media_invoke(cmd->valuestring, params, id->valuestring,
                                                         current_session, &result);
#endif
        if (!handled)
            result = muse_commands_invoke(cmd, params, &health);
        if (!result) {
            cJSON_Delete(message);
            return false;
        }
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "_async"))) {
            cJSON_Delete(result);
            cJSON_Delete(message);
            return true;
        }
        bool known = cJSON_IsString(cmd) && (!strcmp(cmd->valuestring, "device.health") ||
                                             !strcmp(cmd->valuestring, "device.guide"));
        printf("MUSE INVOKE_RECEIVED command=%s\r\n", known ? cmd->valuestring : "unsupported");
        cJSON_AddStringToObject(result, "method", "link.result");
        cJSON_AddStringToObject(result, "id", id->valuestring);
        ok = send_control(session, socket, w, result);
        cJSON_Delete(result);
        if (ok)
            printf("MUSE LINK_RESULT_SENT\r\n");
    }
    cJSON_Delete(message);
    return ok;
}
struct SessionArgs {
    char host[256], vm_id[129], token[2048];
    unsigned port;
    bool tls;
};
static TaskHandle_t session_task_handle;
static TaskHandle_t session_worker_handle;
static StaticTask_t session_worker_tcb;
static StackType_t session_worker_stack[4096]
    __attribute__((section(".psram_noinit"), aligned(16)));
static void *session_worker_args;
static void session_task(void *opaque)
{
    SessionArgs *args = (SessionArgs *)opaque;
    Workspace *w = (Workspace *)kmalloc(sizeof(Workspace), MM_FLAG_HEAP_PSRAM_0);
    Connection socket;
    ClientSession session(backend);
    struct SessionContext {
        ClientSession *session;
        Connection *socket;
        Workspace *w;
    } context{&session, &socket, w};
    (void)context;
#ifdef CONFIG_MUSE_HOME_LINK
    /* Tunnel writes run on this task only, all on stream 2. */
    auto tunnel_emit = [](void *opaque, muse_tunnel_op_t op, const uint8_t *data,
                          size_t length) -> bool {
        auto c = (SessionContext *)opaque;
        ByteSpan service(c->w->service, sizeof(c->w->service)),
            envelope(c->w->envelope, sizeof(c->w->envelope));
        if (op == MUSE_TUNNEL_OPEN) {
            ApplicationRequestView request;
            request.verb = "POST";
            request.path = "/api/gadget/tunnel";
            request.end_body = false;
            if (!c->session
                     ->StartOutboundApplicationRequest(kGadgetService, 2, request, service,
                                                       envelope)
                     .ok())
                return false;
        } else if (op == MUSE_TUNNEL_RESET) {
            ResetView reset;
            reset.code = ResetCode::Cancelled;
            reset.reason = "tunnel reopen";
            if (!c->session->StartOutboundReset(kGadgetService, 2, reset, service, envelope).ok())
                return false;
        } else {
            BodyChunkView body{ConstByteSpan(data, length), false};
            if (!c->session->StartOutboundBodyChunk(kGadgetService, 2, body, service, envelope)
                     .ok())
                return false;
        }
        return flush(*c->session, *c->socket, *c->w);
    };
#endif
#ifdef CONFIG_MUSE_MEDIA
    MuseVoiceIo voice{session, ByteSpan(w ? w->service : nullptr, w ? sizeof(w->service) : 0),
                      ByteSpan(w ? w->envelope : nullptr, w ? sizeof(w->envelope) : 0),
                      [](void *opaque) {
                          auto c = (SessionContext *)opaque;
                          return flush(*c->session, *c->socket, *c->w);
                      },
                      &context};
#endif
    muse_noise_active = true;
    muse_noise_connected = false;
    const char *stage = "allocate";
    size_t registration_bytes = 0;
    if (!w)
        goto finished;
    /* Build/free the command schema before TLS consumes OCRAM. The wire record
     * stays in the existing PSRAM workspace through the handshake. */
    stage = "register-prepare";
    {
        cJSON *r = registration();
        bool encoded = r && encode_control(*w, r, registration_bytes);
        cJSON_Delete(r);
        if (!encoded)
            goto finished;
        printf("MUSE REGISTER_PREPARED bytes=%u ocram_free=%u\r\n",
               (unsigned)(registration_bytes - 4), (unsigned)kfree_size(MM_HEAP_OCRAM_0));
    }
    stage = "connect";
    if (!socket.open(args->host, args->port, args->tls))
        goto finished;
    {
        char authority[272];
        if (args->port == 443 || (!args->tls && args->port == 80))
            snprintf(authority, sizeof(authority), "%s", args->host);
        else
            snprintf(authority, sizeof(authority), "%s:%u", args->host, args->port);
        stage = "websocket";
        if (!socket.upgrade(authority, args->vm_id, args->token))
            goto finished;
    }
    stage = "noise1";
    {
        auto first = session.WriteHandshakeMessage1(ByteSpan(w->wsout, sizeof(w->wsout)));
        if (!first.ok() || !socket.ws_send(w->wsout, first.size()))
            goto finished;
        int n = socket.ws_read(w->in, sizeof(w->in));
        size_t extra = 0;
        stage = "noise2";
        if (n < 0 || !session
                          .ReadHandshakeMessage2(ConstByteSpan(w->in, n),
                                                 ByteSpan(w->service, sizeof(w->service)), extra)
                          .ok())
            goto finished;
        auto third = session.WriteHandshakeMessage3({}, ByteSpan(w->wsout, sizeof(w->wsout)));
        stage = "noise3";
        if (!third.ok() || !socket.ws_send(w->wsout, third.size()))
            goto finished;
        printf("MUSE NOISE_ESTABLISHED\r\n");
        ApplicationRequestView request;
        request.verb = "POST";
        request.path = "/api/gadget/control";
        request.end_body = false;
        auto result = session.StartOutboundApplicationRequest(
            kGadgetService, 1, request, ByteSpan(w->service, sizeof(w->service)),
            ByteSpan(w->envelope, sizeof(w->envelope)));
        stage = "control";
        if (!result.ok()) {
            printf("MUSE CONTROL_REQUEST_ENCODE_FAILED status=%s\r\n", result.status().str());
            goto finished;
        }
        if (!flush(session, socket, *w))
            goto finished;
        stage = "register-send";
        if (!send_encoded_control(session, socket, *w, registration_bytes))
            goto finished;
        printf("MUSE REGISTER_SENT bytes=%u\r\n", (unsigned)(registration_bytes - 4));
    }
    {
        uint8_t *pending = (uint8_t *)kmalloc(8193, MM_FLAG_HEAP_PSRAM_0);
        size_t used = 0;
        bool heartbeat_registered = false, heartbeat_sent = false;
        uint64_t last_heartbeat_us = 0;
        stage = "control-read";
        if (!pending)
            goto finished;
        socket.poll_mode();
        for (;;) {
#ifdef MUSE_ASYNC_RESULTS
            if (!drain_results(session, socket, *w))
                break;
#endif
#ifdef CONFIG_MUSE_HOME_LINK
            if (muse_noise_connected && !muse_home_link_tick(tunnel_emit, &context))
                break;
#endif
#ifdef CONFIG_MUSE_MEDIA
            if (muse_noise_connected && !muse_voice_tick(voice, current_session))
                break;
#endif
            if (muse_control_heartbeat_due(heartbeat_registered, heartbeat_sent,
                                           esp_timer_get_time(), last_heartbeat_us)) {
                cJSON *heartbeat = cJSON_CreateObject();
                bool sent = heartbeat &&
                            cJSON_AddStringToObject(heartbeat, "method", "link.heartbeat") &&
                            send_control(session, socket, *w, heartbeat);
                cJSON_Delete(heartbeat);
                if (!sent) {
                    printf("MUSE LINK_HEARTBEAT_FAILED\r\n");
                    break;
                }
                heartbeat_sent = true;
                last_heartbeat_us = esp_timer_get_time();
                printf("MUSE LINK_HEARTBEAT_SENT\r\n");
            }
            int n = socket.ws_read(w->in, sizeof(w->in));
            if (n == -2)
                continue;
            if (n < 0)
                break;
            HeaderView headers[16];
            auto r = session.ProcessInboundWebSocketPayload(
                ConstByteSpan(w->in, n), ByteSpan(w->frame, sizeof(w->frame)),
                ByteSpan(w->service, sizeof(w->service)), Span<HeaderView>(headers, 16));
            if (!r.ok()) {
                printf("MUSE NOISE_REJECTED %s\r\n", r.status.str());
                break;
            }
            if (r.frame_status != InboundFrameStatus::Complete)
                continue;
#ifdef CONFIG_MUSE_HOME_LINK
            if (r.frame.stream_id == 2) {
                /* Tunnel frames never end the session; muse_home_link reopens the stream. */
                if (r.frame.kind == ServiceFrameKind::Response) {
                    muse_home_link_response(r.frame.response.status, r.frame.response.end_body);
                    if (r.frame.response.body.size())
                        muse_home_link_receive(r.frame.response.body.data(),
                                               r.frame.response.body.size(), false);
                } else if (r.frame.kind == ServiceFrameKind::BodyChunk) {
                    muse_home_link_receive(r.frame.body_chunk.data.data(),
                                           r.frame.body_chunk.data.size(),
                                           r.frame.body_chunk.end_body);
                } else if (r.frame.kind == ServiceFrameKind::Reset)
                    muse_home_link_server_reset();
                continue;
            }
#endif
            if (r.frame.stream_id != 1) {
#ifdef CONFIG_MUSE_MEDIA
                muse_voice_frame(r.frame);
#endif
                continue;
            }
            ConstByteSpan body;
            bool stream_ended;
            if (r.frame.kind == ServiceFrameKind::Response) {
                if (r.frame.response.status >= 400) {
                    printf("MUSE CONTROL_RESPONSE_REJECTED status=%u\r\n",
                           r.frame.response.status);
                    break;
                }
                body = r.frame.response.body;
                stream_ended = r.frame.response.end_body;
            } else if (r.frame.kind == ServiceFrameKind::BodyChunk) {
                body = r.frame.body_chunk.data;
                stream_ended = r.frame.body_chunk.end_body;
            } else {
                if (r.frame.kind == ServiceFrameKind::Reset)
                    printf("MUSE CONTROL_RESET code=%u reason_bytes=%u\r\n",
                           (unsigned)r.frame.reset.code, (unsigned)r.frame.reset.reason.size());
                else
                    printf("MUSE CONTROL_FRAME_ENDED kind=%u\r\n", (unsigned)r.frame.kind);
                break;
            }
            if (body.size() > 8192 - used)
                break;
            if (body.size())
                memcpy(pending + used, body.data(), body.size());
            used += body.size();
            bool valid = true;
            while (used >= 4) {
                uint32_t len = 0;
                for (unsigned i = 0; i < 4; i++)
                    len |= (uint32_t)pending[i] << (8 * i);
                if (len > 8188) {
                    valid = false;
                    break;
                }
                if (used < len + 4)
                    break;
                if (!handle_control(session, socket, *w, pending + 4, len, heartbeat_registered)) {
                    valid = false;
                    break;
                }
                used -= len + 4;
                memmove(pending, pending + len + 4, used);
            }
            if (!valid)
                break;
            // The final body may carry node.unpaired. Dispatch it before closing.
            if (stream_ended) {
                printf("MUSE CONTROL_STREAM_ENDED\r\n");
                break;
            }
        }
        free(pending);
    }
finished:
#ifdef CONFIG_MUSE_HOME_LINK
    muse_home_link_down();
#endif
#ifdef CONFIG_MUSE_MEDIA
    muse_voice_disconnected(current_session);
#endif
    muse_noise_connected = false;
    printf("MUSE SESSION_CLOSED stage=%s\r\n", stage);
    mbedtls_platform_zeroize(args, sizeof(*args));
    free(args);
    free(w);
    /* Destructors must run before vTaskDelete. */
}
static void session_entry(void *opaque)
{
    (void)opaque;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        void *args = session_worker_args;
        session_worker_args = nullptr;
        session_task(args);
        muse_noise_active = false;
        session_task_handle = nullptr;
    }
}
extern "C" void muse_noise_stop(void)
{
    muse_session_stop_requested = true;
}
extern "C" int muse_noise_start(const char *host, unsigned port, const char *vm_id,
                                const char *token, int tls)
{
    if (!tls)
        return -1;
    if (!muse_wifi_ready || !host || !*host || strlen(host) > 255 || !vm_id || !*vm_id ||
        strlen(vm_id) > 128 || !token || !*token || strlen(token) > 2047 || port < 1 ||
        port > 65535 || session_task_handle)
        return -1;
    SessionArgs *args = (SessionArgs *)calloc(1, sizeof(*args));
    if (!args)
        return -1;
#ifdef MUSE_ASYNC_RESULTS
    if (!result_queue)
        result_queue = xQueueCreate(8, sizeof(QueuedResult));
    if (!result_queue) {
        free(args);
        return -1;
    }
#endif
    strcpy(args->host, host);
    strcpy(args->vm_id, vm_id);
    strcpy(args->token, token);
    args->port = port;
    args->tls = tls;
    muse_session_stop_requested = false;
    muse_noise_active = true;
    if (++current_session == 0)
        current_session++;
    /* Reuse a PSRAM-backed worker: internal heap must remain available to
     * Wi-Fi/BLE during provisioning and saved-credential reconnects. */
    if (!session_worker_handle)
        session_worker_handle = xTaskCreateStatic(session_entry, "muse_noise", 4096, nullptr, 5,
                                                  session_worker_stack, &session_worker_tcb);
    if (!session_worker_handle) {
        muse_noise_active = false;
        mbedtls_platform_zeroize(args, sizeof(*args));
        free(args);
        return -1;
    }
    session_worker_args = args;
    session_task_handle = session_worker_handle;
    xTaskNotifyGive(session_worker_handle);
    return 0;
}
#ifdef MUSE_ASYNC_RESULTS
extern "C" bool muse_noise_session_current(uint32_t generation)
{
    return generation && generation == current_session && muse_noise_active &&
           !muse_session_stop_requested;
}
extern "C" uint32_t muse_noise_session_id(void)
{
    return muse_noise_connected ? current_session : 0;
}
extern "C" void muse_noise_queue_result(uint32_t generation, const char *id, cJSON *result)
{
    if (!result)
        return;
    if (!muse_noise_session_current(generation)) {
        cJSON_Delete(result);
        return;
    }
    if (!id || !cJSON_AddStringToObject(result, "method", "link.result") ||
        !cJSON_AddStringToObject(result, "id", id)) {
        printf("MUSE ASYNC_RESULT_FAILED stage=metadata\r\n");
        cJSON_Delete(result);
        return;
    }
    QueuedResult item{result, generation};
    if (!result_queue || xQueueSend(result_queue, &item, 0) != pdTRUE) {
        printf("MUSE ASYNC_RESULT_FAILED stage=queue\r\n");
        cJSON_Delete(result);
        return;
    }
    printf("MUSE ASYNC_RESULT_QUEUED ocram=%u psram=%u\r\n", (unsigned)kfree_size(MM_HEAP_OCRAM_0),
           (unsigned)kfree_size(MM_HEAP_PSRAM_0));
}

#endif
