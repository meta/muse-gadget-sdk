/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "pam_ota_core.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static void set_err(char *err, size_t cap, const char *msg) {
    if (err && cap > 0) {
        snprintf(err, cap, "%s", msg ? msg : "invalid manifest");
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool pam_ota_parse_sha256(const char *hex, uint8_t out[32]) {
    if (!hex || !out) return false;
    for (size_t i = 0; i < 32; i++) {
        int hi = hex_val(hex[i * 2]);
        int lo = hex_val(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return hex[64] == '\0';
}

bool pam_ota_url_allowed(const char *url) {
    if (!url) return false;
    size_t len = strlen(url);
    const char *scheme = "https://";
    const char *host = "github.com";
    const char *path_prefix = "/utsavdotpro/muse-gadget-sdk/releases/";
    size_t scheme_len = strlen(scheme);
    size_t host_len = strlen(host);
    size_t prefix_len = strlen(path_prefix);

    if (len <= scheme_len + host_len + prefix_len || len >= PAM_OTA_URL_MAX) {
        return false;
    }
    if (strncasecmp(url, scheme, scheme_len) != 0) return false;
    if (strncasecmp(url + scheme_len, host, host_len) != 0) return false;
    const char *path = url + scheme_len + host_len;
    if (strncmp(path, path_prefix, prefix_len) != 0) return false;
    /* Must have at least one character after the prefix. */
    if (path[prefix_len] == '\0') return false;

    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7f) return false;
        if (c == '\\' || c == '?' || c == '#' || c == '@') return false;
    }

    /* Reject empty double-slash or dot-dot traversal segments in path. */
    const char *p = path;
    while (*p) {
        if (*p == '/') {
            if (p[1] == '/') return false;
            p++;
            continue;
        }
        const char *seg = p;
        while (*p && *p != '/') p++;
        size_t seg_len = (size_t)(p - seg);
        if ((seg_len == 1 && seg[0] == '.') ||
            (seg_len == 2 && seg[0] == '.' && seg[1] == '.')) {
            return false;
        }
    }
    /* Reject trailing slash (download URL must name an asset). */
    if (url[len - 1] == '/') return false;
    return true;
}

static bool valid_token_str(const char *s, size_t min_len, size_t max_len) {
    if (!s) return false;
    size_t n = strlen(s);
    if (n < min_len || n > max_len) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 0x20 || c >= 0x7f) return false;
    }
    return true;
}

static bool valid_hex_range(const char *s, size_t min_len, size_t max_len) {
    if (!s) return false;
    size_t n = strlen(s);
    if (n < min_len || n > max_len) return false;
    for (size_t i = 0; i < n; i++) {
        if (hex_val(s[i]) < 0) return false;
    }
    return true;
}

static bool valid_filename(const char *s) {
    if (!valid_token_str(s, 5, PAM_OTA_FILE_MAX - 1)) return false;
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0) return false;
    if (strchr(s, '/') || strchr(s, '\\') || strstr(s, "..")) return false;
    size_t n = strlen(s);
    return n >= 5 && strcmp(s + n - 4, ".bin") == 0;
}

static void parse_ver(const char *s, long out[3]) {
    out[0] = out[1] = out[2] = 0;
    if (!s) return;
    if (*s == 'v' || *s == 'V') s++;
    for (int i = 0; i < 3 && *s; i++) {
        char *end;
        out[i] = strtol(s, &end, 10);
        if (end == s) break;
        s = end;
        if (*s == '.') s++; else break;
    }
}

/* Strict semantic-version precedence: MAJOR.MINOR.PATCH decides, build
 * metadata (`+g<sha>`, `.dirty`) is ignored, and equal numbers are not newer
 * whatever the strings differ in. 999.0.0 was a placeholder every build
 * carried before version.txt held a real release, so a device running it
 * takes any candidate that is not also 999.0.0. */
bool pam_ota_version_is_newer(const char *cand, const char *cur) {
    if (cur && strcmp(cur, "999.0.0") == 0) return cand && strcmp(cand, cur) != 0;
    long a[3], b[3];
    parse_ver(cand, a);
    parse_ver(cur, b);
    for (int i = 0; i < 3; i++) {
        if (a[i] != b[i]) return a[i] > b[i];
    }
    return false;
}

/* ---- Minimal strict JSON flat-object parser ---- */

typedef struct {
    const char *s;
    size_t len;
    size_t pos;
} json_cur_t;

static void skip_ws(json_cur_t *c) {
    while (c->pos < c->len) {
        char ch = c->s[c->pos];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            c->pos++;
        } else {
            break;
        }
    }
}

static bool parse_string(json_cur_t *c, char *out, size_t cap) {
    if (c->pos >= c->len || c->s[c->pos] != '"') return false;
    c->pos++;
    size_t n = 0;
    while (c->pos < c->len) {
        unsigned char ch = (unsigned char)c->s[c->pos++];
        if (ch == '"') {
            if (out) {
                if (n >= cap) return false;
                out[n] = '\0';
            }
            return true;
        }
        if (ch < 0x20) return false; /* unescaped control char */
        if (ch == '\\') {
            if (c->pos >= c->len) return false;
            char esc = c->s[c->pos++];
            char decoded;
            switch (esc) {
                case '"':  decoded = '"'; break;
                case '\\': decoded = '\\'; break;
                case '/':  decoded = '/'; break;
                case 'b':  decoded = '\b'; break;
                case 'f':  decoded = '\f'; break;
                case 'n':  decoded = '\n'; break;
                case 'r':  decoded = '\r'; break;
                case 't':  decoded = '\t'; break;
                default:   return false; /* reject \uXXXX for strictness in manifest fields */
            }
            if (out) {
                if (n + 1 >= cap) return false;
                out[n++] = decoded;
            }
        } else {
            if (out) {
                if (n + 1 >= cap) return false;
                out[n++] = (char)ch;
            }
        }
    }
    return false; /* unterminated string */
}

static bool parse_uint(json_cur_t *c, uint64_t *out) {
    if (c->pos >= c->len) return false;
    unsigned char first = (unsigned char)c->s[c->pos];
    if (first < '0' || first > '9') return false;
    if (first == '0' && c->pos + 1 < c->len) {
        unsigned char next = (unsigned char)c->s[c->pos + 1];
        if (next >= '0' && next <= '9') return false; /* leading zero */
    }
    uint64_t val = 0;
    while (c->pos < c->len) {
        unsigned char ch = (unsigned char)c->s[c->pos];
        if (ch < '0' || ch > '9') break;
        uint64_t digit = (uint64_t)(ch - '0');
        if (val > (UINT64_MAX - digit) / 10u) return false;
        val = val * 10u + digit;
        c->pos++;
    }
    /* Reject fractional or exponent forms for integer fields. */
    if (c->pos < c->len && (c->s[c->pos] == '.' || c->s[c->pos] == 'e' || c->s[c->pos] == 'E')) {
        return false;
    }
    *out = val;
    return true;
}

static bool skip_unknown_scalar(json_cur_t *c) {
    if (c->pos >= c->len) return false;
    char ch = c->s[c->pos];
    if (ch == '"') {
        return parse_string(c, NULL, 0);
    }
    if (ch == 't') {
        if (c->len - c->pos >= 4 && memcmp(c->s + c->pos, "true", 4) == 0) {
            c->pos += 4;
            return true;
        }
        return false;
    }
    if (ch == 'f') {
        if (c->len - c->pos >= 5 && memcmp(c->s + c->pos, "false", 5) == 0) {
            c->pos += 5;
            return true;
        }
        return false;
    }
    if (ch == 'n') {
        if (c->len - c->pos >= 4 && memcmp(c->s + c->pos, "null", 4) == 0) {
            c->pos += 4;
            return true;
        }
        return false;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        if (ch == '-') c->pos++;
        if (c->pos >= c->len || c->s[c->pos] < '0' || c->s[c->pos] > '9') return false;
        while (c->pos < c->len && c->s[c->pos] >= '0' && c->s[c->pos] <= '9') c->pos++;
        if (c->pos < c->len && c->s[c->pos] == '.') {
            c->pos++;
            if (c->pos >= c->len || c->s[c->pos] < '0' || c->s[c->pos] > '9') return false;
            while (c->pos < c->len && c->s[c->pos] >= '0' && c->s[c->pos] <= '9') c->pos++;
        }
        return true;
    }
    return false;
}

enum {
    SEEN_SCHEMA  = 1u << 0,
    SEEN_BOARD   = 1u << 1,
    SEEN_VERSION = 1u << 2,
    SEEN_GIT_SHA = 1u << 3,
    SEEN_FILE    = 1u << 4,
    SEEN_URL     = 1u << 5,
    SEEN_SHA256  = 1u << 6,
    SEEN_SIZE    = 1u << 7,
    SEEN_ALL     = 0xffu,
};

bool pam_ota_parse_manifest(const char *json, size_t len,
                            const char *expected_board,
                            size_t max_slot_size,
                            pam_ota_manifest_t *out,
                            char *err, size_t err_cap) {
    if (!json || len == 0 || !expected_board || !*expected_board || !out) {
        set_err(err, err_cap, "Invalid manifest input");
        return false;
    }
    if (len > PAM_OTA_MANIFEST_MAX_BYTES) {
        set_err(err, err_cap, "Manifest too large");
        return false;
    }
    if (memchr(json, '\0', len) != NULL) {
        set_err(err, err_cap, "Manifest contains NUL byte");
        return false;
    }
    if (max_slot_size < PAM_OTA_MIN_IMAGE_BYTES || max_slot_size > PAM_OTA_MAX_SLOT_BYTES) {
        max_slot_size = PAM_OTA_MAX_SLOT_BYTES;
    }

    pam_ota_manifest_t m;
    memset(&m, 0, sizeof(m));
    json_cur_t c = { .s = json, .len = len, .pos = 0 };
    unsigned seen = 0;

    skip_ws(&c);
    if (c.pos >= c.len || c.s[c.pos] != '{') {
        set_err(err, err_cap, "Invalid manifest JSON");
        return false;
    }
    c.pos++;
    skip_ws(&c);
    if (c.pos >= c.len) {
        set_err(err, err_cap, "Truncated manifest");
        return false;
    }
    if (c.s[c.pos] == '}') {
        set_err(err, err_cap, "Empty manifest");
        return false;
    }

    for (;;) {
        char key[32];
        skip_ws(&c);
        if (!parse_string(&c, key, sizeof(key))) {
            set_err(err, err_cap, "Invalid manifest key");
            return false;
        }
        skip_ws(&c);
        if (c.pos >= c.len || c.s[c.pos] != ':') {
            set_err(err, err_cap, "Invalid manifest syntax");
            return false;
        }
        c.pos++;
        skip_ws(&c);

        if (strcmp(key, "schema") == 0) {
            uint64_t v = 0;
            if (seen & SEEN_SCHEMA) { set_err(err, err_cap, "Duplicate schema field"); return false; }
            if (!parse_uint(&c, &v)) { set_err(err, err_cap, "Invalid schema field"); return false; }
            if (v != 1u) { set_err(err, err_cap, "Unsupported manifest schema"); return false; }
            m.schema = 1;
            seen |= SEEN_SCHEMA;
        } else if (strcmp(key, "board") == 0) {
            if (seen & SEEN_BOARD) { set_err(err, err_cap, "Duplicate board field"); return false; }
            if (!parse_string(&c, m.board, sizeof(m.board))) {
                set_err(err, err_cap, "Invalid board field");
                return false;
            }
            seen |= SEEN_BOARD;
        } else if (strcmp(key, "version") == 0) {
            if (seen & SEEN_VERSION) { set_err(err, err_cap, "Duplicate version field"); return false; }
            if (!parse_string(&c, m.version, sizeof(m.version))) {
                set_err(err, err_cap, "Invalid version field");
                return false;
            }
            seen |= SEEN_VERSION;
        } else if (strcmp(key, "git_sha") == 0) {
            if (seen & SEEN_GIT_SHA) { set_err(err, err_cap, "Duplicate git_sha field"); return false; }
            if (!parse_string(&c, m.git_sha, sizeof(m.git_sha))) {
                set_err(err, err_cap, "Invalid git_sha field");
                return false;
            }
            seen |= SEEN_GIT_SHA;
        } else if (strcmp(key, "file") == 0) {
            if (seen & SEEN_FILE) { set_err(err, err_cap, "Duplicate file field"); return false; }
            if (!parse_string(&c, m.file, sizeof(m.file))) {
                set_err(err, err_cap, "Invalid file field");
                return false;
            }
            seen |= SEEN_FILE;
        } else if (strcmp(key, "url") == 0) {
            if (seen & SEEN_URL) { set_err(err, err_cap, "Duplicate url field"); return false; }
            if (!parse_string(&c, m.url, sizeof(m.url))) {
                set_err(err, err_cap, "Invalid url field");
                return false;
            }
            seen |= SEEN_URL;
        } else if (strcmp(key, "sha256") == 0) {
            if (seen & SEEN_SHA256) { set_err(err, err_cap, "Duplicate sha256 field"); return false; }
            if (!parse_string(&c, m.sha256_hex, sizeof(m.sha256_hex))) {
                set_err(err, err_cap, "Invalid sha256 field");
                return false;
            }
            seen |= SEEN_SHA256;
        } else if (strcmp(key, "size") == 0) {
            uint64_t v = 0;
            if (seen & SEEN_SIZE) { set_err(err, err_cap, "Duplicate size field"); return false; }
            if (!parse_uint(&c, &v)) { set_err(err, err_cap, "Invalid size field"); return false; }
            if (v < PAM_OTA_MIN_IMAGE_BYTES || v > max_slot_size) {
                set_err(err, err_cap, "Invalid firmware size");
                return false;
            }
            m.size = (size_t)v;
            seen |= SEEN_SIZE;
        } else {
            if (!skip_unknown_scalar(&c)) {
                set_err(err, err_cap, "Invalid manifest field");
                return false;
            }
        }

        skip_ws(&c);
        if (c.pos >= c.len) {
            set_err(err, err_cap, "Truncated manifest");
            return false;
        }
        if (c.s[c.pos] == ',') {
            c.pos++;
            continue;
        }
        if (c.s[c.pos] == '}') {
            c.pos++;
            break;
        }
        set_err(err, err_cap, "Invalid manifest syntax");
        return false;
    }

    skip_ws(&c);
    if (c.pos != c.len) {
        set_err(err, err_cap, "Trailing data in manifest");
        return false;
    }
    if ((seen & SEEN_ALL) != SEEN_ALL) {
        set_err(err, err_cap, "Incomplete manifest");
        return false;
    }
    if (strcmp(m.board, expected_board) != 0) {
        set_err(err, err_cap, "Wrong board in manifest");
        return false;
    }
    if (!valid_token_str(m.version, 1, PAM_OTA_VERSION_MAX - 1)) {
        set_err(err, err_cap, "Invalid version in manifest");
        return false;
    }
    if (!valid_hex_range(m.git_sha, 8, 40)) {
        set_err(err, err_cap, "Invalid git_sha in manifest");
        return false;
    }
    if (!valid_filename(m.file)) {
        set_err(err, err_cap, "Invalid filename in manifest");
        return false;
    }
    if (!pam_ota_url_allowed(m.url)) {
        set_err(err, err_cap, "Disallowed update URL");
        return false;
    }
    /* Ensure url ends with "/<file>". */
    size_t ulen = strlen(m.url);
    size_t flen = strlen(m.file);
    if (ulen <= flen + 1 || m.url[ulen - flen - 1] != '/' ||
        strcmp(m.url + ulen - flen, m.file) != 0) {
        set_err(err, err_cap, "URL does not match file");
        return false;
    }
    if (!pam_ota_parse_sha256(m.sha256_hex, m.sha256)) {
        set_err(err, err_cap, "Invalid sha256 in manifest");
        return false;
    }

    *out = m;
    return true;
}
