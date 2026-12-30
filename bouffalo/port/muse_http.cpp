#include "muse_connection.hpp"
#include "muse_http.h"
#include "muse_json.h"
#include "mm.h"
#ifdef CONFIG_MUSE_MEDIA
#include "muse_display.h"
#endif
static bool http_line(Connection &socket, char *line, size_t cap)
{
    size_t n = 0;
    while (n + 1 < cap) {
        if (!socket.io_read_all(line + n, 1))
            return false;
        n++;
        if (n >= 2 && line[n - 2] == '\r' && line[n - 1] == '\n') {
            line[n - 2] = 0;
            return true;
        }
    }
    return false;
}
static bool http_value_is(const char *value, const char *expected)
{
    while (*value == ' ' || *value == '\t')
        value++;
    size_t n = strlen(expected);
    if (strncasecmp(value, expected, n))
        return false;
    value += n;
    while (*value == ' ' || *value == '\t')
        value++;
    return !*value;
}
struct ApiUrl {
    char host[256], path[1800], authority[320];
    unsigned port;
};
static bool api_url(const char *url, ApiUrl &out)
{
    if (!url || strncmp(url, "https://", 8) || strlen(url) > 2047)
        return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= 32 || *p == 127 || *p == '#' || *p == '\\')
            return false;
    const char *start = url + 8, *slash = strpbrk(start, "/?");
    bool query_only = slash && *slash == '?';
    size_t n = slash ? (size_t)(slash - start) : strlen(start);
    if (!n || n >= sizeof(out.authority) || memchr(start, '@', n))
        return false;
    memcpy(out.authority, start, n);
    out.authority[n] = 0;
    if (n >= sizeof(out.host) || (slash && strlen(slash) + query_only >= sizeof(out.path)))
        return false;
    strcpy(out.host, out.authority);
    out.port = 443;
    char *colon = strrchr(out.host, ':');
    if (colon) {
        char *end;
        unsigned long port = strtoul(colon + 1, &end, 10);
        if (strspn(colon + 1, "0123456789") != strlen(colon + 1) ||
            end == colon + 1 || *end || !port || port > 65535)
            return false;
        *colon = 0;
        out.port = port;
    }
    if (query_only)
        out.path[0] = '/';
    strcpy(out.path + query_only, slash ? slash : "/");
    return *out.host && strspn(out.host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") ==
                            strlen(out.host);
}
#ifdef CONFIG_MUSE_MEDIA
extern "C" bool muse_media_https_url(const char *url)
{
    ApiUrl parsed;
    return api_url(url, parsed);
}
static bool same_origin(const ApiUrl &a, const ApiUrl &b)
{
    return a.port == b.port && !strcasecmp(a.host, b.host);
}
extern "C" bool muse_media_same_origin(const char *a, const char *b)
{
    ApiUrl first, second;
    return api_url(a, first) && api_url(b, second) && same_origin(first, second);
}
/* CDN policy/cookie headers can exceed the scratch buffer. Retain their
 * prefix and consume the whole line without allocating their full value.
 * Count all bytes, including discarded bytes, against the header budget. */
static int image_header_line(Connection &socket, char *line, size_t cap, size_t &total,
                             size_t &wire_bytes, bool &truncated, int64_t deadline)
{
    size_t stored = 0;
    wire_bytes = 0;
    truncated = false;
    char previous = 0;
    for (;;) {
        if (esp_timer_get_time() > deadline)
            return MUSE_IMAGE_TIMEOUT;
        char byte;
        if (!socket.io_read_all(&byte, 1)) {
            printf("MUSE IMAGE_HEADER_REJECTED reason=read bytes=%u\r\n", (unsigned)wire_bytes);
            return MUSE_IMAGE_HEADERS;
        }
        wire_bytes++;
        if (++total > 65536) {
            printf("MUSE IMAGE_HEADER_REJECTED reason=budget\r\n");
            return MUSE_IMAGE_HEADERS;
        }
        if (byte == '\n' && previous == '\r') {
            if (!truncated && stored && line[stored - 1] == '\r')
                stored--;
            line[stored] = 0;
            return 0;
        }
        if (!byte || byte == '\n' || (previous == '\r') ||
            ((unsigned char)byte < 32 && byte != '\r' && byte != '\t')) {
            printf("MUSE IMAGE_HEADER_REJECTED reason=syntax\r\n");
            return MUSE_IMAGE_HEADERS;
        }
        if (stored + 1 < cap)
            line[stored++] = byte;
        else
            truncated = true;
        previous = byte;
    }
}
static int download_asset(const char *url, uint8_t **data, size_t *length, bool audio,
                          uint32_t tts_epoch = 0, const char *origin = nullptr)
{
    if (!data || !length)
        return -1;
    *data = nullptr;
    *length = 0;
    if (!url || strlen(url) > 2047)
        return -1;
    char current[2048];
    strcpy(current, url);
    ApiUrl trusted;
    if (origin && !api_url(origin, trusted))
        return -1;
    int64_t deadline = esp_timer_get_time() + 50000000;
    for (unsigned redirects = 0; redirects <= 3; redirects++) {
        ApiUrl parsed;
        if (!api_url(current, parsed) || (origin && !same_origin(parsed, trusted)))
            return -1;
        Connection socket;
        socket.operation(deadline, tts_epoch);
        if (!socket.open(parsed.host, parsed.port, true))
            return MUSE_IMAGE_CONNECT;
        if (esp_timer_get_time() > deadline)
            return MUSE_IMAGE_TIMEOUT;
        char *request = (char *)malloc(strlen(parsed.path) + strlen(parsed.authority) + 256);
        if (!request)
            return -1;
        int n =
            sprintf(request,
                    "GET %s HTTP/1.1\r\nHost: %s\r\nAccept: "
                    "%s,application/octet-stream,*/*\r\nAccept-Encoding: identity\r\nConnection: "
                    "close\r\n\r\n",
                    parsed.path, parsed.authority, audio ? "audio/mpeg,audio/wav" : "image/jpeg");
        bool sent = socket.io_write_all(request, n);
        mbedtls_platform_zeroize(request, n);
        free(request);
        if (!sent)
            return MUSE_IMAGE_WRITE;
        char line[2048], location[2048] = {};
        int status = 0;
        if (!http_line(socket, line, sizeof(line)) || sscanf(line, "HTTP/%*s %d", &status) != 1)
            return MUSE_IMAGE_STATUS;
        printf("MUSE IMAGE_HTTP_STATUS status=%d\r\n", status);
        long content_length = -1;
        bool chunked = false;
        size_t headers = 0;
        while (true) {
            size_t wire_bytes;
            bool truncated;
            int rc = image_header_line(socket, line, sizeof(line), headers, wire_bytes, truncated,
                                       deadline);
            if (rc)
                return rc;
            if (!*line)
                break;
            if (!strchr(line, ':')) {
                printf("MUSE IMAGE_HEADER_REJECTED reason=field\r\n");
                return MUSE_IMAGE_HEADERS;
            }
            if (truncated) {
                if (!strncasecmp(line, "Content-Length:", 15) ||
                    !strncasecmp(line, "Transfer-Encoding:", 18) ||
                    !strncasecmp(line, "Content-Encoding:", 17) ||
                    !strncasecmp(line, "Location:", 9)) {
                    printf("MUSE IMAGE_HEADER_REJECTED reason=critical_value_too_long\r\n");
                    return MUSE_IMAGE_HEADERS;
                }
                printf("MUSE IMAGE_HEADER_SKIPPED bytes=%u\r\n", (unsigned)wire_bytes);
                continue;
            }
            if (!strncasecmp(line, "Content-Length:", 15)) {
                char *end;
                errno = 0;
                long parsed_length = strtol(line + 15, &end, 10);
                if (end == line + 15 || errno == ERANGE)
                    return MUSE_IMAGE_HEADERS;
                while (*end == ' ' || *end == '\t')
                    end++;
                if (*end || parsed_length < 0 ||
                    (content_length >= 0 && content_length != parsed_length))
                    return MUSE_IMAGE_HEADERS;
                content_length = parsed_length;
                printf("MUSE IMAGE_LENGTH bytes=%ld\r\n", content_length);
                if (content_length > 2097152)
                    return MUSE_IMAGE_LIMIT;
            }
            if (!strncasecmp(line, "Transfer-Encoding:", 18)) {
                if (!http_value_is(line + 18, "chunked"))
                    return MUSE_IMAGE_ENCODING;
                chunked = true;
            }
            if (!strncasecmp(line, "Content-Encoding:", 17) &&
                !http_value_is(line + 17, "identity"))
                return MUSE_IMAGE_ENCODING;
            if (!strncasecmp(line, "Content-Type:", 13)) {
                const char *type = line + 13;
                while (*type == ' ')
                    type++;
                printf("MUSE IMAGE_CONTENT_TYPE %s\r\n",
                       !strncasecmp(type, "image/jpeg", 10)   ? "jpeg"
                       : !strncasecmp(type, "image/png", 9)   ? "png"
                       : !strncasecmp(type, "image/webp", 10) ? "webp"
                                                              : "other");
            }
            if (!strncasecmp(line, "Location:", 9)) {
                const char *value = line + 9;
                while (*value == ' ' || *value == '\t')
                    value++;
                if (strlen(value) >= sizeof(location))
                    return -1;
                strcpy(location, value);
            }
        }
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            if (!*location || redirects == 3)
                return MUSE_IMAGE_REDIRECT;
            if (location[0] == '/' && location[1] == '/')
                return MUSE_IMAGE_REDIRECT;
            if (location[0] == '/') {
                int used = snprintf(current, sizeof(current), "https://%s%s",
                                    parsed.authority, location);
                if (used < 0 || (size_t)used >= sizeof(current))
                    return -1;
            } else
                strcpy(current, location);
            continue;
        }
        if (status != 200)
            return MUSE_IMAGE_HTTP;
        size_t capacity = content_length > 0 && !chunked ? (size_t)content_length : 2097152;
        auto buffer = (uint8_t *)kmalloc(capacity, MM_FLAG_HEAP_PSRAM_0);
        if (!buffer)
            return MUSE_IMAGE_MEMORY;
        size_t used = 0;
        bool ok = true;
        if (chunked) {
            while (ok) {
                if (esp_timer_get_time() > deadline || !http_line(socket, line, sizeof(line))) {
                    ok = false;
                    break;
                }
                char *end;
                unsigned long size = strtoul(line, &end, 16);
                if (end == line || (*end && *end != ';') || size > capacity - used) {
                    ok = false;
                    break;
                }
                if (!size) {
                    size_t trailers = 0;
                    do {
                        if (!http_line(socket, line, sizeof(line))) {
                            ok = false;
                            break;
                        }
                        trailers += strlen(line) + 2;
                        if (trailers > 4096) {
                            ok = false;
                            break;
                        }
                    } while (*line);
                    break;
                }
                while (size) {
                    size_t count = size > 4096 ? 4096 : size;
                    if (esp_timer_get_time() > deadline ||
                        !socket.io_read_all(buffer + used, count)) {
                        ok = false;
                        break;
                    }
                    size -= count;
                    used += count;
                }
                char crlf[2];
                if (ok && (!socket.io_read_all(crlf, 2) || memcmp(crlf, "\r\n", 2)))
                    ok = false;
            }
        } else if (content_length >= 0) {
            while (used < (size_t)content_length) {
                size_t count = (size_t)content_length - used;
                if (count > 4096)
                    count = 4096;
                if (esp_timer_get_time() > deadline || !socket.io_read_all(buffer + used, count)) {
                    ok = false;
                    break;
                }
                used += count;
            }
        } else {
            while (used < capacity) {
                if (esp_timer_get_time() > deadline) {
                    ok = false;
                    break;
                }
                int got = socket.io_read_some(buffer + used,
                                              capacity - used > 4096 ? 4096 : capacity - used);
                if (got == MBEDTLS_ERR_SSL_WANT_READ || got == MBEDTLS_ERR_SSL_WANT_WRITE)
                    continue;
                if (got < 0) {
                    ok = false;
                    break;
                }
                if (!got)
                    break;
                used += got;
            }
            if (used == capacity)
                ok = false;
        }
        if (!ok || !used) {
            kfree(buffer);
            return esp_timer_get_time() > deadline ? MUSE_IMAGE_TIMEOUT : MUSE_IMAGE_BODY;
        }
        *data = buffer;
        *length = used;
        printf("MUSE IMAGE_DOWNLOADED bytes=%u\r\n", (unsigned)used);
        return 0;
    }
    return -1;
}
extern "C" int muse_download_image(const char *url, uint8_t **data, size_t *length)
{
    return download_asset(url, data, length, false);
}
extern "C" int muse_download_audio(const char *url, uint8_t **data, size_t *length)
{
    return download_asset(url, data, length, true);
}
extern "C" int muse_download_tts_audio(const char *url, const char *origin, uint8_t **data,
                                        size_t *length, uint32_t epoch)
{
    return download_asset(url, data, length, true, epoch, origin);
}
#endif
static int json_request(const char *url, const char *method, const char *token, const char *body,
                        char **response, int *http_status, bool account_api, uint32_t tts_epoch = 0)
{
    if (response)
        *response = nullptr;
    if (http_status)
        *http_status = 0;
    if (!response || !http_status || (account_api && (!token || !*token)) ||
        (token && strpbrk(token, "\r\n")) || !method ||
        (strcmp(method, "GET") && strcmp(method, "POST")))
        return -1;
    ApiUrl parsed;
    if (!api_url(url, parsed))
        return -1;
    int64_t budget = tts_epoch ? 300000000LL : 35000000LL;
    int64_t deadline = esp_timer_get_time() + budget;
    Connection socket;
    socket.operation(deadline, tts_epoch, tts_epoch ? budget : 15000000LL);
    if (!socket.open(parsed.host, parsed.port, true))
        return -1;
    char auth[2112] = {};
    if (token && *token)
        snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", token);
    size_t body_len = body ? strlen(body) : 0,
           cap = strlen(auth) + strlen(parsed.path) + strlen(parsed.authority) + body_len + 512;
    printf("MUSE HTTP_PREPARE account=%u body_bytes=%u\r\n", account_api ? 1U : 0U,
           (unsigned)body_len);
    char *request = (char *)kmalloc(cap, MM_FLAG_HEAP_PSRAM_0);
    if (!request)
        return -1;
    int n =
        snprintf(request, cap,
                 "%s %s HTTP/1.1\r\nHost: %s\r\n%sX-API-Version: 1.0.0\r\nAccept: "
                 "application/json\r\nAccept-Encoding: identity\r\nContent-Type: "
                 "application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n%s",
                 method, parsed.path, parsed.authority, auth, (unsigned)body_len, body ? body : "");
    mbedtls_platform_zeroize(auth, sizeof(auth));
    bool written = n > 0 && (size_t)n < cap && socket.io_write_all(request, n);
    mbedtls_platform_zeroize(request, cap);
    free(request);
    if (!written)
        return -1;
    printf("MUSE HTTP_REQUEST_SENT account=%u\r\n", account_api ? 1U : 0U);
    char line[2048];
    if (!http_line(socket, line, sizeof(line)) || sscanf(line, "HTTP/%*s %d", http_status) != 1)
        return -1;
    printf("MUSE HTTP_RESPONSE_STATUS status=%d\r\n", *http_status);
    bool chunked = false;
    long content_length = -1;
    size_t header_bytes = 0;
    while (true) {
        if (!http_line(socket, line, sizeof(line)))
            return -1;
        header_bytes += strlen(line) + 2;
        if (header_bytes > 16384)
            return -1;
        if (!*line)
            break;
        if (!strncasecmp(line, "Content-Length:", 15)) {
            char *end;
            errno = 0;
            long value = strtol(line + 15, &end, 10);
            if (end == line + 15 || errno == ERANGE)
                return -1;
            while (*end == ' ' || *end == '\t')
                end++;
            if (*end || value < 0 || value > 32768 ||
                (content_length >= 0 && content_length != value))
                return -1;
            content_length = value;
        }
        if (!strncasecmp(line, "Transfer-Encoding:", 18)) {
            if (http_value_is(line + 18, "chunked"))
                chunked = true;
            else
                return -1;
        }
        if (!strncasecmp(line, "Content-Encoding:", 17) && !http_value_is(line + 17, "identity"))
            return -1;
    }
    char *result = (char *)kmalloc(32769, MM_FLAG_HEAP_PSRAM_0);
    if (!result)
        return -1;
    size_t used = 0;
    bool ok = true;
    if (chunked) {
        while (ok) {
            if (esp_timer_get_time() > deadline) {
                ok = false;
                break;
            }
            if (!http_line(socket, line, sizeof(line))) {
                ok = false;
                break;
            }
            char *end;
            unsigned long chunk = strtoul(line, &end, 16);
            if (end == line || (*end && *end != ';') || chunk > 32768 - used) {
                ok = false;
                break;
            }
            if (!chunk) {
                size_t trailers = 0;
                do {
                    if (!http_line(socket, line, sizeof(line))) {
                        ok = false;
                        break;
                    }
                    trailers += strlen(line) + 2;
                    if (trailers > 4096) {
                        ok = false;
                        break;
                    }
                } while (*line);
                break;
            }
            if (!socket.io_read_all(result + used, chunk)) {
                ok = false;
                break;
            }
            used += chunk;
            char crlf[2];
            if (!socket.io_read_all(crlf, 2) || crlf[0] != '\r' || crlf[1] != '\n') {
                ok = false;
                break;
            }
        }
    } else if (content_length >= 0) {
        used = (size_t)content_length;
        ok = !used || socket.io_read_all(result, used);
    } else {
        while (used < 32768) {
            if (esp_timer_get_time() > deadline) {
                ok = false;
                break;
            }
            int got = socket.io_read_some(result + used, 32768 - used);
            if (got == MBEDTLS_ERR_SSL_WANT_READ || got == MBEDTLS_ERR_SSL_WANT_WRITE)
                continue;
            if (got < 0) {
                ok = false;
                break;
            }
            if (!got)
                break;
            used += got;
            result[used] = 0;
            {
                cJSON *complete = muse_json_parse(result);
                bool object = cJSON_IsObject(complete);
                cJSON_Delete(complete);
                if (object)
                    break;
            }
        }
        if (used == 32768)
            ok = false;
    }
    if (!ok) {
        mbedtls_platform_zeroize(result, 32769);
        free(result);
        return -1;
    }
    result[used] = 0;
    *response = result;
    printf("MUSE HTTPS_RESULT status=%d bytes=%u\r\n", *http_status, (unsigned)used);
    return 0;
}
extern "C" int muse_https_json(const char *url, const char *method, const char *token,
                               const char *body, char **response, int *status)
{
    return json_request(url, method, token, body, response, status, true);
}
#ifdef CONFIG_MUSE_LOCAL_TTS
extern "C" int muse_post_json(const char *url, const char *body, char **response, int *status,
                              uint32_t epoch)
{
    return json_request(url, "POST", nullptr, body, response, status, false, epoch);
}
#endif
