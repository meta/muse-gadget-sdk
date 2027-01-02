#pragma once
/* Shared bounded socket/TLS transport for cloud sessions and HTTP resources. */
#include "muse_platform.h"
#include "muse_media.h"
#include "muse_ca.h"
#include "noise_upgrade.h"
#include "task.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/dns.h"
#include "lwip/inet.h"
#include "mbedtls/ssl.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/platform_util.h"
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <strings.h>
#if __has_include("private_ca.h")
#include "private_ca.h"
#endif
extern volatile bool muse_session_stop_requested;
class Connection
{
  public:
    Connection()
    {
        mbedtls_net_init(&net);
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&conf);
        mbedtls_x509_crt_init(&ca);
    }
    ~Connection()
    {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
        mbedtls_x509_crt_free(&ca);
        mbedtls_net_free(&net);
    }
    static int rng(void *, unsigned char *out, size_t n)
    {
        esp_fill_random(out, n);
        return 0;
    }
    void poll_mode(void)
    {
        struct timeval timeout = {.tv_sec = 0, .tv_usec = 200000};
        lwip_setsockopt(net.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        poll_enabled = true;
    }
    void operation(int64_t deadline, uint32_t generation = 0, int64_t timeout = 15000000)
    {
        operation_deadline = deadline;
        operation_epoch = generation;
        read_timeout_us = timeout;
    }
    bool operation_valid(void)
    {
        return (!operation_deadline || esp_timer_get_time() < operation_deadline) &&
               (!operation_epoch || muse_media_operation_current(operation_epoch));
    }
    static int recv_cb(void *ctx, unsigned char *out, size_t n)
    {
        auto socket = (mbedtls_net_context *)ctx;
        int got = lwip_recv(socket->fd, out, n, 0);
        if (got < 0) {
            /* SO_RCVTIMEO can return EAGAIN on a blocking socket. The SDK's
             * net_would_block() only recognizes sockets marked O_NONBLOCK. */
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                return MBEDTLS_ERR_SSL_WANT_READ;
            return MBEDTLS_ERR_NET_RECV_FAILED;
        }
        return got;
    }
    bool open(const char *host, unsigned port, bool secure)
    {
        if (!operation_valid())
            return false;
        char service[8];
        snprintf(service, sizeof(service), "%u", port);
        struct addrinfo hints = {}, *address = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        int rc = 0;
        for (unsigned attempt = 0; attempt < 3; attempt++) {
            if (!operation_valid())
                return false;
            rc = lwip_getaddrinfo(host, service, &hints, &address);
            if (!rc)
                break;
            vTaskDelay(pdMS_TO_TICKS(500 * (attempt + 1)));
        }
        if (rc) {
            printf("MUSE DNS_ERROR %d server=%s\r\n", rc, ipaddr_ntoa(dns_getserver(0)));
            return false;
        }
        char resolved[16];
        auto ipv4 = (struct sockaddr_in *)address->ai_addr;
        lwip_inet_ntop(AF_INET, &ipv4->sin_addr, resolved, sizeof(resolved));
        lwip_freeaddrinfo(address);
        rc = mbedtls_net_connect(&net, resolved, service, MBEDTLS_NET_PROTO_TCP);
        if (rc) {
            // The SDK closes the failed socket without clearing the stored descriptor.
            net.fd = -1;
            printf("MUSE TCP_CONNECT_ERROR %d\r\n", rc);
            return false;
        }
        if (!operation_valid())
            return false;
        struct timeval timeout = {.tv_sec = 10, .tv_usec = 0};
        lwip_setsockopt(net.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        lwip_setsockopt(net.fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        tls = secure;
        if (!tls)
            return true;
        if (!muse_clock_ready()) {
            printf("MUSE TLS_TIME_NOT_READY\r\n");
            return false;
        }
        rc = mbedtls_x509_crt_parse(&ca, (const uint8_t *)muse_ca_pem, sizeof(muse_ca_pem));
#ifdef MUSE_PRIVATE_CA_PEM
        if (!rc)
            rc = mbedtls_x509_crt_parse(&ca, (const uint8_t *)MUSE_PRIVATE_CA_PEM,
                                        strlen(MUSE_PRIVATE_CA_PEM) + 1);
#endif
        if (rc) {
            printf("MUSE TLS_CA_PARSE_ERROR %d\r\n", rc);
            return false;
        }
        rc = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT);
        if (rc) {
            printf("MUSE TLS_CONFIG_ERROR %d\r\n", rc);
            return false;
        }
        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&conf, &ca, nullptr);
        mbedtls_ssl_conf_rng(&conf, rng, nullptr);
        rc = mbedtls_ssl_setup(&ssl, &conf);
        if (!rc)
            rc = mbedtls_ssl_set_hostname(&ssl, host);
        if (rc) {
            printf("MUSE TLS_SETUP_ERROR %d\r\n", rc);
            return false;
        }
        mbedtls_ssl_set_bio(&ssl, &net, mbedtls_net_send, recv_cb, nullptr);
        int64_t started = esp_timer_get_time();
        do {
            rc = mbedtls_ssl_handshake(&ssl);
            if (!operation_valid() || esp_timer_get_time() - started > 30000000) {
                rc = MBEDTLS_ERR_SSL_TIMEOUT;
                break;
            }
        } while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
        if (rc || mbedtls_ssl_get_verify_result(&ssl)) {
            printf("MUSE TLS_VERIFY_ERROR %d flags=%u\r\n", rc,
                   (unsigned)mbedtls_ssl_get_verify_result(&ssl));
            return false;
        }
        printf("MUSE TLS_VERIFIED %s\r\n", mbedtls_ssl_get_ciphersuite(&ssl));
        return true;
    }
    int io_read_some(void *buf, size_t n)
    {
        if (!operation_valid())
            return MBEDTLS_ERR_SSL_TIMEOUT;
        int r = tls ? mbedtls_ssl_read(&ssl, (uint8_t *)buf, n) : recv_cb(&net, (uint8_t *)buf, n);
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
            return 0;
        return r;
    }
    bool io_read_all(void *buf, size_t n)
    {
        auto p = static_cast<uint8_t *>(buf);
        int64_t start = esp_timer_get_time();
        while (n) {
            if (!operation_valid() || (session_mode && muse_session_stop_requested) ||
                esp_timer_get_time() - start > read_timeout_us)
                return false;
            int r = tls ? mbedtls_ssl_read(&ssl, p, n) : recv_cb(&net, p, n);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
                continue;
            if (r <= 0)
                return false;
            p += r;
            n -= r;
        }
        return true;
    }
    bool io_write_all(const void *buf, size_t n)
    {
        auto p = static_cast<const uint8_t *>(buf);
        while (n) {
            if (!operation_valid())
                return false;
            int r = tls ? mbedtls_ssl_write(&ssl, p, n) : mbedtls_net_send(&net, p, n);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
                continue;
            if (r <= 0)
                return false;
            p += r;
            n -= r;
        }
        return true;
    }
    bool ws_send(const uint8_t *buf, size_t n, uint8_t op = 2)
    {
        uint8_t head[8], mask[4], scratch[512];
        size_t h = 0;
        if (n > 65535 || (op >= 8 && n > 125))
            return false;
        head[h++] = 0x80 | op;
        if (n < 126)
            head[h++] = 0x80 | (uint8_t)n;
        else {
            head[h++] = 0xfe;
            head[h++] = n >> 8;
            head[h++] = n;
        }
        esp_fill_random(mask, sizeof(mask));
        memcpy(head + h, mask, 4);
        h += 4;
        if (!io_write_all(head, h))
            return false;
        for (size_t offset = 0; offset < n;) {
            size_t count = n - offset;
            if (count > sizeof(scratch))
                count = sizeof(scratch);
            for (size_t i = 0; i < count; i++)
                scratch[i] = buf[offset + i] ^ mask[(offset + i) % 4];
            if (!io_write_all(scratch, count))
                return false;
            offset += count;
        }
        last_ws_write = esp_timer_get_time();
        return true;
    }
    int ws_read(uint8_t *buf, size_t capacity)
    {
        size_t total = 0;
        bool continuation = false, text_message = false;
        for (;;) {
            uint8_t h[2], ext[8];
            /* An idle link is valid. Only an incomplete frame gets a read deadline. */
            for (;;) {
                if (muse_session_stop_requested || !muse_wifi_ready)
                    return -1;
                int64_t now = esp_timer_get_time();
                if (ping_pending && now - ping_started > 30000000) {
                    printf("MUSE WS_PING_TIMEOUT\r\n");
                    return -1;
                }
                if (!ping_pending && now - last_ws_write >= 20000000) {
                    esp_fill_random(ping_payload, sizeof(ping_payload));
                    if (!ws_send(ping_payload, sizeof(ping_payload), 9))
                        return -1;
                    ping_pending = true;
                    ping_started = now;
                    printf("MUSE WS_PING_SENT\r\n");
                }
                int got = io_read_some(h, 1);
                if (got == MBEDTLS_ERR_SSL_WANT_READ || got == MBEDTLS_ERR_SSL_WANT_WRITE ||
                    got == MBEDTLS_ERR_SSL_TIMEOUT) {
                    if (poll_enabled && !continuation && !total)
                        return -2;
                    vTaskDelay(pdMS_TO_TICKS(20));
                    continue;
                }
                if (got != 1) {
                    printf("MUSE WS_READ_ENDED code=%d errno=%d\r\n", got, errno);
                    return -1;
                }
                break;
            }
            if (!io_read_all(h + 1, 1)) {
                printf("MUSE WS_HEADER_READ_FAILED\r\n");
                return -1;
            }
            bool final = h[0] & 0x80;
            uint8_t op = h[0] & 15;
            if ((h[0] & 0x70) || (h[1] & 0x80))
                return -1;
            uint64_t n = h[1] & 127;
            if (n == 126) {
                if (!io_read_all(ext, 2))
                    return -1;
                n = (unsigned(ext[0]) << 8) | ext[1];
            } else if (n == 127) {
                if (!io_read_all(ext, 8))
                    return -1;
                n = 0;
                for (unsigned i = 0; i < 8; i++)
                    n = (n << 8) | ext[i];
            }
            if (op >= 8) {
                uint8_t ctrl[125];
                if (!final || n > 125 || !io_read_all(ctrl, n))
                    return -1;
                if (op == 8) {
                    unsigned code = n >= 2 ? ((unsigned)ctrl[0] << 8) | ctrl[1] : 0;
                    printf("MUSE WS_CLOSE code=%u\r\n", code);
                    return -1;
                }
                if (op == 9) {
                    if (!ws_send(ctrl, n, 10))
                        return -1;
                } else if (op == 10) {
                    if (ping_pending && n == sizeof(ping_payload) &&
                        !memcmp(ctrl, ping_payload, n)) {
                        ping_pending = false;
                        printf("MUSE WS_PONG_RECEIVED\r\n");
                    }
                } else
                    return -1;
                continue;
            }
            if ((!continuation && op != 1 && op != 2) || (continuation && op != 0)) {
                printf("MUSE WS_OPCODE_REJECTED %u\r\n", op);
                return -1;
            }
            if (!continuation)
                text_message = op == 1;
            if (text_message) {
                if (n > 65535)
                    return -1;
                uint8_t discard[128];
                uint64_t left = n;
                while (left) {
                    size_t count = left > sizeof(discard) ? sizeof(discard) : (size_t)left;
                    if (!io_read_all(discard, count))
                        return -1;
                    left -= count;
                }
                printf("MUSE WS_TEXT_IGNORED bytes=%u\r\n", (unsigned)n);
                continuation = !final;
                if (final)
                    text_message = false;
                continue;
            }
            if (n > capacity - total) {
                printf("MUSE WS_PAYLOAD_TOO_LARGE\r\n");
                return -1;
            }
            if (!io_read_all(buf + total, n))
                return -1;
            total += n;
            if (final)
                return (int)total;
            continuation = true;
        }
    }
    bool upgrade(const char *host, const char *vm, const char *token)
    {
        session_mode = true;
        char *request = (char *)malloc(8192);
        if (!request)
            return false;
        int n = noise_upgrade_build_request("/v1/noise", vm, host, token, request, 8192);
        bool ok = n > 0 && io_write_all(request, n);
        mbedtls_platform_zeroize(request, 8192);
        free(request);
        if (!ok)
            return false;
        char response[4096];
        size_t used = 0;
        while (used < sizeof(response) - 1) {
            if (!io_read_all(response + used, 1))
                return false;
            used++;
            if (used >= 4 && !memcmp(response + used - 4, "\r\n\r\n", 4))
                break;
        }
        if (used < 4 || memcmp(response + used - 4, "\r\n\r\n", 4))
            return false;
        response[used] = 0;
        int status = noise_upgrade_status_code(response, used);
        if (status != 101 || !strstr(response, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=")) {
            printf("MUSE WS_UPGRADE_ERROR HTTP=%d\r\n", status);
            return false;
        }
        return true;
    }

  private:
    mbedtls_net_context net;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
    bool tls = false, session_mode = false;
    int64_t last_ws_write = 0, ping_started = 0;
    bool ping_pending = false;
    uint8_t ping_payload[4] = {};
    bool poll_enabled = false;
    int64_t operation_deadline = 0, read_timeout_us = 15000000;
    uint32_t operation_epoch = 0;
};
