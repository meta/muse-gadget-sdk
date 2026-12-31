# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Host tests for Pam puck OTA manifest validation, version checks, and gate proof."""

from __future__ import annotations

import hashlib
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def _compile_and_run(sources: list[Path], includes: list[Path], tmp: Path, name: str) -> str:
    compiler = shlex.split(os.environ.get("CC", "cc"))
    if not compiler or shutil.which(compiler[0]) is None:
        raise unittest.SkipTest("C compiler unavailable")
    binary = tmp / name
    cmd = [
        *compiler,
        "-std=c11",
        "-D_GNU_SOURCE",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-DLINK_FAKE_CUSTOM_TASKS=1",
        "-DLINK_FAKE_CUSTOM_TIMER=1",
        "-DLINK_FAKE_CUSTOM_CURRENT_TASK=1",
        *[arg for inc in includes for arg in ("-I", str(inc))],
        *map(str, sources),
        "-o",
        str(binary),
    ]
    comp = subprocess.run(cmd, capture_output=True, text=True)
    if comp.returncode != 0:
        raise AssertionError(f"compile failed:\n{comp.stdout}\n{comp.stderr}")
    run = subprocess.run([str(binary)], capture_output=True, text=True)
    if run.returncode != 0:
        raise AssertionError(f"test binary failed ({run.returncode}):\n{run.stdout}\n{run.stderr}")
    return run.stdout


class PamOtaCoreTest(unittest.TestCase):
    def test_manifest_validation_and_versions(self) -> None:
        harness = r"""
#include "pam_ota_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *BOARD = "muse-gadget-waveshare-s3-175c";
static const char *SHA = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static void expect_ok(const char *json) {
    pam_ota_manifest_t m;
    char err[96] = "";
    bool ok = pam_ota_parse_manifest(json, strlen(json), BOARD, PAM_OTA_MAX_SLOT_BYTES, &m, err, sizeof(err));
    if (!ok) {
        fprintf(stderr, "expected OK, got err=%s\njson=%s\n", err, json);
    }
    assert(ok);
    assert(m.schema == 1);
    assert(strcmp(m.board, BOARD) == 0);
}

static void expect_fail(const char *json, const char *label) {
    pam_ota_manifest_t m;
    char err[96] = "";
    bool ok = pam_ota_parse_manifest(json, strlen(json), BOARD, PAM_OTA_MAX_SLOT_BYTES, &m, err, sizeof(err));
    if (ok) {
        fprintf(stderr, "expected FAIL for %s\njson=%s\n", label, json);
    }
    assert(!ok);
    assert(err[0] != '\0');
}

int main(void) {
    char buf[5000];
    snprintf(buf, sizeof(buf),
        "{\"schema\":1,\"board\":\"%s\",\"version\":\"1.0.0+g7c00e7ea\","
        "\"git_sha\":\"7c00e7ea14118d485252ab3d6c952ccfb5e4ce2c\","
        "\"file\":\"pam-puck-1.0.0-g7c00e7ea.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/pam-puck-1.0.0-g7c00e7ea/pam-puck-1.0.0-g7c00e7ea.bin\","
        "\"sha256\":\"%s\",\"size\":1234567,\"extra_note\":\"ignored\"}",
        BOARD, SHA);
    expect_ok(buf);

    /* The clean semver release shape (pam-puck-vX.Y.Z); the parser stays
     * permissive about build metadata, so the +g fixture above still passes. */
    snprintf(buf, sizeof(buf),
        "{\"schema\":1,\"board\":\"%s\",\"version\":\"1.1.0\","
        "\"git_sha\":\"%s\","
        "\"file\":\"pam-puck-v1.1.0.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/pam-puck-v1.1.0/pam-puck-v1.1.0.bin\","
        "\"sha256\":\"%s\",\"size\":1234567}",
        BOARD, "5a6031f5f193da1079b111a2f39eac29a78076a4", SHA);
    expect_ok(buf);

    /* Wrong schema values */
    expect_fail(
        "{\"schema\":2,\"board\":\"muse-gadget-waveshare-s3-175c\",\"version\":\"1.0.1\","
        "\"git_sha\":\"7c00e7ea\",\"file\":\"fw.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":1024}",
        "schema 2");
    expect_fail(
        "{\"schema\":\"1\",\"board\":\"muse-gadget-waveshare-s3-175c\",\"version\":\"1.0.1\","
        "\"git_sha\":\"7c00e7ea\",\"file\":\"fw.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":1024}",
        "schema string");
    expect_fail(
        "{\"schema\":1.0,\"board\":\"muse-gadget-waveshare-s3-175c\",\"version\":\"1.0.1\","
        "\"git_sha\":\"7c00e7ea\",\"file\":\"fw.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":1024}",
        "schema float");

    /* Wrong board */
    expect_fail(
        "{\"schema\":1,\"board\":\"muse-gadget-other\",\"version\":\"1.0.1\","
        "\"git_sha\":\"7c00e7ea\",\"file\":\"fw.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":1024}",
        "wrong board");

    /* URL allowlist checks */
    assert(pam_ota_url_allowed("https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/pam-puck-1.0.0/fw.bin"));
    assert(!pam_ota_url_allowed("http://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin"));
    assert(!pam_ota_url_allowed("https://evil.example/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin"));
    assert(!pam_ota_url_allowed("https://github.com.evil.example/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin"));
    assert(!pam_ota_url_allowed("https://github.com/meta/muse-gadget-sdk/releases/download/t/fw.bin"));
    assert(!pam_ota_url_allowed("https://github.com/utsavdotpro/muse-gadget-sdk/raw/main/fw.bin"));
    assert(!pam_ota_url_allowed("https://user@github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin"));
    assert(!pam_ota_url_allowed("https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/../fw.bin"));
    assert(!pam_ota_url_allowed("https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin?x=1"));
    assert(!pam_ota_url_allowed("https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin#h"));
    assert(!pam_ota_url_allowed("https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/"));

    /* URL / file mismatch */
    expect_fail(
        "{\"schema\":1,\"board\":\"muse-gadget-waveshare-s3-175c\",\"version\":\"1.0.1\","
        "\"git_sha\":\"7c00e7ea\",\"file\":\"other.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":1024}",
        "url file mismatch");

    /* Bad sha256 */
    expect_fail(
        "{\"schema\":1,\"board\":\"muse-gadget-waveshare-s3-175c\",\"version\":\"1.0.1\","
        "\"git_sha\":\"7c00e7ea\",\"file\":\"fw.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"deadbeef\",\"size\":1024}",
        "short sha256");
    expect_fail(
        "{\"schema\":1,\"board\":\"muse-gadget-waveshare-s3-175c\",\"version\":\"1.0.1\","
        "\"git_sha\":\"7c00e7ea\",\"file\":\"fw.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"zzzz456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":1024}",
        "non-hex sha256");

    /* Bad sizes */
    expect_fail(
        "{\"schema\":1,\"board\":\"muse-gadget-waveshare-s3-175c\",\"version\":\"1.0.1\","
        "\"git_sha\":\"7c00e7ea\",\"file\":\"fw.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":4194305}",
        "size > 4MiB");
    expect_fail(
        "{\"schema\":1,\"board\":\"muse-gadget-waveshare-s3-175c\",\"version\":\"1.0.1\","
        "\"git_sha\":\"7c00e7ea\",\"file\":\"fw.bin\","
        "\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"size\":100}",
        "size too small");

    /* Truncated / trailing / duplicate / missing */
    expect_fail("{\"schema\":1,\"board\":\"muse-gadget-waveshare-s3-175c\"", "truncated");
    expect_fail("{}", "empty");
    snprintf(buf, sizeof(buf),
        "{\"schema\":1,\"board\":\"%s\",\"version\":\"1.0.1\",\"git_sha\":\"7c00e7ea\","
        "\"file\":\"fw.bin\",\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"%s\",\"size\":1024} junk", BOARD, SHA);
    expect_fail(buf, "trailing");
    snprintf(buf, sizeof(buf),
        "{\"schema\":1,\"schema\":1,\"board\":\"%s\",\"version\":\"1.0.1\",\"git_sha\":\"7c00e7ea\","
        "\"file\":\"fw.bin\",\"url\":\"https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin\","
        "\"sha256\":\"%s\",\"size\":1024}", BOARD, SHA);
    expect_fail(buf, "duplicate");

    /* Oversize (> 4096 bytes) */
    memset(buf, ' ', 4200);
    buf[0] = '{';
    buf[4199] = '}';
    buf[4200] = '\0';
    expect_fail(buf, "oversize");

    /* Embedded NUL */
    {
        const char with_nul[] = "{\"schema\":1}\0extra";
        pam_ota_manifest_t m;
        char err[96] = "";
        assert(!pam_ota_parse_manifest(with_nul, sizeof(with_nul) - 1, BOARD,
                                       PAM_OTA_MAX_SLOT_BYTES, &m, err, sizeof(err)));
    }

    /* Version comparisons: strict semver precedence, build metadata ignored. */
    assert(!pam_ota_version_is_newer("1.0.0+g7c00e7ea", "1.0.0+g7c00e7ea"));
    assert(!pam_ota_version_is_newer("1.0.0+gdeadbeef", "1.0.0+g7c00e7ea"));
    assert(pam_ota_version_is_newer("1.0.1", "1.0.0+g7c00e7ea"));
    assert(pam_ota_version_is_newer("1.1.0", "1.0.9"));
    assert(!pam_ota_version_is_newer("0.9.9", "1.0.0+g7c00e7ea"));
    /* The 1.0.0+g builds -> the first clean semantic release. */
    assert(pam_ota_version_is_newer("1.1.0", "1.0.0+g5a6031f5"));
    /* A clean release and its own dev build are never newer than each other. */
    assert(!pam_ota_version_is_newer("1.1.0+gdeadbeef", "1.1.0"));
    assert(!pam_ota_version_is_newer("1.1.0", "1.1.0+gdeadbeef"));
    assert(!pam_ota_version_is_newer("1.1.0", "1.1.0"));
    /* Patch and major precedence. */
    assert(pam_ota_version_is_newer("1.1.1", "1.1.0"));
    assert(!pam_ota_version_is_newer("1.1.0", "1.1.1"));
    assert(pam_ota_version_is_newer("2.0.0", "1.9.9"));
    assert(!pam_ota_version_is_newer("1.9.9", "2.0.0"));
    /* Placeholder. */
    assert(pam_ota_version_is_newer("1.0.0", "999.0.0"));
    assert(pam_ota_version_is_newer("1.1.0", "999.0.0"));
    assert(!pam_ota_version_is_newer("999.0.0", "999.0.0"));

    puts("pam_ota_core passed");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as name:
            tmp = Path(name)
            (tmp / "harness.c").write_text(harness)
            out = _compile_and_run(
                [ROOT / "main/pam_ota_core.c", tmp / "harness.c"],
                [tmp, ROOT / "main"],
                tmp,
                "pam_ota_core_test",
            )
            self.assertIn("pam_ota_core passed", out)


class PamOtaEngineGateTest(unittest.TestCase):
    def test_gate_and_pinned_sha256_enforcement(self) -> None:
        model_id = "muse-gadget-waveshare-s3-175c"
        model_hash = ",".join(f"0x{b:02x}" for b in hashlib.sha256(model_id.encode()).digest()[:8])

        # Tiny real SHA-256 implementation for mbedtls/md.h fake.
        mbedtls_fake = r"""
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MBEDTLS_MD_SHA256 6

typedef struct { int type; } mbedtls_md_info_t;
typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t data[64];
    uint32_t datalen;
} mbedtls_md_context_t;

static inline uint32_t _rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static void _sha256_transform(mbedtls_md_context_t *ctx, const uint8_t d[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t m[64];
    for (int i = 0; i < 16; i++) {
        m[i] = ((uint32_t)d[i*4] << 24) | ((uint32_t)d[i*4+1] << 16) |
               ((uint32_t)d[i*4+2] << 8) | d[i*4+3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = _rotr(m[i-15], 7) ^ _rotr(m[i-15], 18) ^ (m[i-15] >> 3);
        uint32_t s1 = _rotr(m[i-2], 17) ^ _rotr(m[i-2], 19) ^ (m[i-2] >> 10);
        m[i] = m[i-16] + s0 + m[i-7] + s1;
    }
    uint32_t a=ctx->state[0], b=ctx->state[1], c=ctx->state[2], dd=ctx->state[3];
    uint32_t e=ctx->state[4], f=ctx->state[5], g=ctx->state[6], h=ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = _rotr(e, 6) ^ _rotr(e, 11) ^ _rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k[i] + m[i];
        uint32_t S0 = _rotr(a, 2) ^ _rotr(a, 13) ^ _rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h=g; g=f; f=e; e=dd+t1; dd=c; c=b; b=a; a=t1+t2;
    }
    ctx->state[0]+=a; ctx->state[1]+=b; ctx->state[2]+=c; ctx->state[3]+=dd;
    ctx->state[4]+=e; ctx->state[5]+=f; ctx->state[6]+=g; ctx->state[7]+=h;
}

static inline const mbedtls_md_info_t *mbedtls_md_info_from_type(int type) {
    static const mbedtls_md_info_t info = { MBEDTLS_MD_SHA256 };
    return type == MBEDTLS_MD_SHA256 ? &info : NULL;
}
static inline void mbedtls_md_init(mbedtls_md_context_t *ctx) { memset(ctx, 0, sizeof(*ctx)); }
static inline void mbedtls_md_free(mbedtls_md_context_t *ctx) { (void)ctx; }
static inline int mbedtls_md_setup(mbedtls_md_context_t *ctx, const mbedtls_md_info_t *info, int hmac) {
    (void)ctx; (void)hmac; return info ? 0 : -1;
}
static inline int mbedtls_md_starts(mbedtls_md_context_t *ctx) {
    ctx->datalen = 0; ctx->bitlen = 0;
    ctx->state[0]=0x6a09e667u; ctx->state[1]=0xbb67ae85u;
    ctx->state[2]=0x3c6ef372u; ctx->state[3]=0xa54ff53au;
    ctx->state[4]=0x510e527fu; ctx->state[5]=0x9b05688cu;
    ctx->state[6]=0x1f83d9abu; ctx->state[7]=0x5be0cd19u;
    return 0;
}
static inline int mbedtls_md_update(mbedtls_md_context_t *ctx, const unsigned char *buf, size_t len) {
    for (size_t i = 0; i < len; i++) {
        ctx->data[ctx->datalen++] = buf[i];
        if (ctx->datalen == 64) {
            _sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512;
            ctx->datalen = 0;
        }
    }
    return 0;
}
static inline int mbedtls_md_finish(mbedtls_md_context_t *ctx, unsigned char out[32]) {
    uint32_t i = ctx->datalen;
    ctx->data[i++] = 0x80;
    if (ctx->datalen < 56) {
        while (i < 56) ctx->data[i++] = 0;
    } else {
        while (i < 64) ctx->data[i++] = 0;
        _sha256_transform(ctx, ctx->data);
        memset(ctx->data, 0, 56);
    }
    ctx->bitlen += (uint64_t)ctx->datalen * 8u;
    for (int j = 0; j < 8; j++) ctx->data[63 - j] = (uint8_t)(ctx->bitlen >> (j * 8));
    _sha256_transform(ctx, ctx->data);
    for (int j = 0; j < 4; j++) {
        out[j]    = (uint8_t)(ctx->state[0] >> (24 - j * 8));
        out[j+4]  = (uint8_t)(ctx->state[1] >> (24 - j * 8));
        out[j+8]  = (uint8_t)(ctx->state[2] >> (24 - j * 8));
        out[j+12] = (uint8_t)(ctx->state[3] >> (24 - j * 8));
        out[j+16] = (uint8_t)(ctx->state[4] >> (24 - j * 8));
        out[j+20] = (uint8_t)(ctx->state[5] >> (24 - j * 8));
        out[j+24] = (uint8_t)(ctx->state[6] >> (24 - j * 8));
        out[j+28] = (uint8_t)(ctx->state[7] >> (24 - j * 8));
    }
    return 0;
}
"""
        # Build a synthetic valid image (512 bytes) and its real SHA-256.
        img = bytearray(512)
        img[0] = 0xE9  # ESP_IMAGE_HEADER_MAGIC
        img[12] = 9    # ESP32-S3 chip_id LE
        # esp_app_desc_t at offset 32
        img[32:36] = (0xABCD5432).to_bytes(4, "little")
        ver = b"1.0.1+gdeadbeef"
        img[48 : 48 + len(ver)] = ver
        # muse_board_desc_t at offset 288
        img[288:292] = (0x4442474D).to_bytes(4, "little")  # MGBD
        img[292] = 1  # layout
        img[293] = 0x04  # MUSE_BOARD_DESC_F_MODEL
        img[294:296] = (9).to_bytes(2, "little")
        img[288 + 56 : 288 + 64] = hashlib.sha256(model_id.encode()).digest()[:8]
        good_sha = hashlib.sha256(img).digest()
        bad_sha = bytearray(good_sha)
        bad_sha[0] ^= 0xFF

        img_hex = ", ".join(f"0x{b:02x}" for b in img)
        good_hex = ", ".join(f"0x{b:02x}" for b in good_sha)
        bad_hex = ", ".join(f"0x{b:02x}" for b in bad_sha)

        harness = f"""
#include "ota.h"
#include "esp_app_desc.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "freertos/task.h"
#include "config_store.h"
#include "muse_restart.h"
#include "stack_monitor.h"
#include "bootloader_common.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t IMG[512] = {{ {img_hex} }};
static const uint8_t GOOD_SHA[32] = {{ {good_hex} }};
static const uint8_t BAD_SHA[32] = {{ {bad_hex} }};

static char s_running_ver[32] = "1.0.0+g7c00e7ea";
static esp_app_desc_t s_desc;
const esp_app_desc_t *esp_app_get_description(void) {{
    memset(&s_desc, 0, sizeof(s_desc));
    memcpy(s_desc.version, s_running_ver, sizeof(s_running_ver));
    return &s_desc;
}}

static int64_t s_now_us = 1000;
int64_t esp_timer_get_time(void) {{ return s_now_us; }}
void vTaskDelay(int t) {{ (void)t; }}
void stack_monitor_record(stack_monitor_t *p) {{ (void)p; }}
void esp_restart(void) {{}}

static int s_tasks_created;
static TaskFunction_t s_pending_fn;
static void *s_pending_arg;
BaseType_t xTaskCreate(TaskFunction_t fn, const char *n, unsigned s, void *arg, unsigned p, TaskHandle_t *h) {{
    (void)n; (void)s; (void)p; (void)h;
    s_tasks_created++;
    s_pending_fn = fn;
    s_pending_arg = arg;
    return pdPASS;
}}
void vTaskDelete(TaskHandle_t h) {{ (void)h; }}

static char s_verify_val[128];
static int s_sets, s_erases;
bool config_set_str(const char *k, const char *v) {{
    assert(strcmp(k, "ota_verify") == 0);
    s_sets++;
    snprintf(s_verify_val, sizeof(s_verify_val), "%s", v);
    return true;
}}
bool config_get_str(const char *k, char *out, size_t cap) {{
    if (strcmp(k, "ota_verify") == 0 && s_verify_val[0]) {{
        snprintf(out, cap, "%s", s_verify_val);
        return true;
    }}
    return false;
}}
bool config_erase_key(const char *k) {{
    if (strcmp(k, "ota_verify") == 0) {{ s_erases++; s_verify_val[0] = 0; }}
    return true;
}}

static esp_partition_t s_target = {{ .type = 0, .subtype = 0x11, .address = 0x420000 }};
static int s_ota_begins, s_ota_aborts, s_ota_ends, s_set_boot;
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *p) {{ (void)p; return &s_target; }}
const esp_partition_t *esp_ota_get_running_partition(void) {{ return &s_target; }}
esp_err_t esp_ota_begin(const esp_partition_t *p, size_t s, esp_ota_handle_t *h) {{
    (void)p; (void)s; s_ota_begins++; *h = 1; return ESP_OK;
}}
esp_err_t esp_ota_write(esp_ota_handle_t h, const void *d, size_t n) {{
    (void)h; (void)d; (void)n; return ESP_OK;
}}
esp_err_t esp_ota_abort(esp_ota_handle_t h) {{ (void)h; s_ota_aborts++; return ESP_OK; }}
esp_err_t esp_ota_end(esp_ota_handle_t h) {{ (void)h; s_ota_ends++; return ESP_OK; }}
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p) {{ (void)p; s_set_boot++; return ESP_OK; }}
bool bootloader_common_check_chip_revision_validity(const esp_image_header_t *h, bool o) {{ (void)h; (void)o; return true; }}

struct fake_esp_http_client {{
    char url[512];
    size_t pos;
    int status;
    size_t body_len;
}};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *cfg) {{
    struct fake_esp_http_client *c = calloc(1, sizeof(*c));
    snprintf(c->url, sizeof(c->url), "%s", cfg->url);
    c->status = 200;
    c->body_len = sizeof(IMG);
    return c;
}}
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c) {{ free(c); return ESP_OK; }}
esp_err_t esp_http_client_open(esp_http_client_handle_t c, int w) {{ (void)c; (void)w; return ESP_OK; }}
esp_err_t esp_http_client_close(esp_http_client_handle_t c) {{ (void)c; return ESP_OK; }}
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c) {{ return (int64_t)c->body_len; }}
int esp_http_client_get_status_code(esp_http_client_handle_t c) {{ return c->status; }}
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t c, int ms) {{ (void)c; (void)ms; return ESP_OK; }}
esp_err_t esp_http_client_set_redirection(esp_http_client_handle_t c) {{ (void)c; return ESP_OK; }}
esp_err_t esp_http_client_clear_response_buffer(esp_http_client_handle_t c) {{ (void)c; return ESP_OK; }}
esp_err_t esp_http_client_get_url(esp_http_client_handle_t c, char *u, int l) {{
    snprintf(u, (size_t)l, "%s", c->url); return ESP_OK;
}}
int esp_http_client_read(esp_http_client_handle_t c, char *buf, int len) {{
    size_t rem = c->body_len - c->pos;
    if (rem == 0) return 0;
    size_t n = rem < (size_t)len ? rem : (size_t)len;
    memcpy(buf, IMG + c->pos, n);
    c->pos += n;
    return (int)n;
}}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c) {{
    return c->pos == c->body_len;
}}
esp_err_t esp_crt_bundle_attach(void *p) {{ (void)p; return ESP_OK; }}
const char *esp_err_to_name(esp_err_t e) {{ return e == ESP_OK ? "ESP_OK" : "ESP_FAIL"; }}

static ota_result_t s_last_res;
static char s_last_detail[96];
static int s_cb_count, s_prog_count, s_last_pct;
static void on_ev(const ota_event_t *ev, void *u) {{
    (void)u;
    s_cb_count++;
    s_last_res = ev->result;
    snprintf(s_last_detail, sizeof(s_last_detail), "%s", ev->detail ? ev->detail : "");
}}
static void on_prog(size_t done, size_t total, void *u) {{
    (void)u;
    s_prog_count++;
    s_last_pct = total ? (int)((done * 100) / total) : -1;
}}

static void reset_counters(void) {{
    s_tasks_created = s_sets = s_erases = s_ota_begins = s_ota_aborts = s_ota_ends = s_set_boot = 0;
    s_cb_count = s_prog_count = 0;
    s_last_pct = -1;
    s_last_detail[0] = 0;
    s_verify_val[0] = 0;
    s_pending_fn = NULL;
    s_pending_arg = NULL;
    ota_release(OTA_OWNER_WIFI);
}}

int main(void) {{
    /* 1. Gate proof: stock/Link OTA stays disabled even with CONFIG_MUSE_PAM_OTA=1. */
    assert(!ota_is_enabled());
    assert(!ota_wifi_refused());

    reset_counters();
    ota_start("https://example.com/stock.bin", true, on_ev, NULL);
    assert(s_cb_count == 1 && s_last_res == OTA_RESULT_SKIPPED);
    assert(s_tasks_created == 0 && s_ota_begins == 0 && s_set_boot == 0);

    reset_counters();
    ota_start_or_restart("https://example.com/remote.bin", true, on_ev, NULL);
    assert(s_cb_count == 1 && s_last_res == OTA_RESULT_SKIPPED);
    assert(s_tasks_created == 0 && s_ota_begins == 0 && s_set_boot == 0);

    /* 2. Pinned OTA refuses http:// URL immediately. */
    reset_counters();
    ota_start_pinned("http://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin",
                     GOOD_SHA, sizeof(IMG), on_ev, on_prog, NULL);
    assert(s_cb_count == 1 && s_last_res == OTA_RESULT_REFUSED && s_tasks_created == 0);

    /* 3. Pinned OTA with wrong SHA-256 aborts BEFORE esp_ota_set_boot_partition. */
    reset_counters();
    ota_start_pinned("https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin",
                     BAD_SHA, sizeof(IMG), on_ev, on_prog, NULL);
    assert(s_tasks_created == 1 && s_pending_fn != NULL);
    s_pending_fn(s_pending_arg);
    assert(s_cb_count == 1 && s_last_res == OTA_RESULT_FAILED);
    assert(strcmp(s_last_detail, "checksum mismatch") == 0);
    assert(s_ota_begins == 1 && s_ota_aborts == 1);
    assert(s_ota_ends == 0 && s_set_boot == 0 && s_sets == 0);

    /* 4. Pinned OTA with size mismatch aborts BEFORE esp_ota_set_boot_partition. */
    reset_counters();
    ota_start_pinned("https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin",
                     GOOD_SHA, sizeof(IMG) + 100, on_ev, on_prog, NULL);
    s_pending_fn(s_pending_arg);
    assert(s_cb_count == 1 && s_last_res == OTA_RESULT_FAILED);
    assert(s_ota_aborts == 1 && s_set_boot == 0 && s_sets == 0);

    /* 5. Pinned OTA with matching SHA-256 and size applies and reports progress. */
    reset_counters();
    ota_start_pinned("https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin",
                     GOOD_SHA, sizeof(IMG), on_ev, on_prog, NULL);
    s_pending_fn(s_pending_arg);
    assert(s_cb_count == 1 && s_last_res == OTA_RESULT_APPLIED);
    assert(s_ota_begins == 1 && s_ota_aborts == 0 && s_ota_ends == 1 && s_set_boot == 1 && s_sets == 1);
    assert(s_prog_count >= 1 && s_last_pct == 100);

    /* 6. Pinned OTA with same version skips cleanly. */
    strcpy(s_running_ver, "1.0.1+gdeadbeef");
    reset_counters();
    ota_start_pinned("https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/t/fw.bin",
                     GOOD_SHA, sizeof(IMG), on_ev, on_prog, NULL);
    s_pending_fn(s_pending_arg);
    assert(s_cb_count == 1 && s_last_res == OTA_RESULT_SKIPPED);
    assert(s_ota_begins == 0 && s_set_boot == 0);

    puts("pam_ota_engine_gate passed");
    return 0;
}}
"""
        with tempfile.TemporaryDirectory() as name:
            tmp = Path(name)
            (tmp / "sdkconfig.h").write_text(
                "#define CONFIG_MUSE_PAM_OTA 1\n"
                "#define CONFIG_HOMEHUB_OTA_ENABLED 0\n"
                "#define CONFIG_HOMEHUB_OTA_BOOT 0\n"
                "#define CONFIG_HOMEHUB_DEV_BUILD 1\n"
                "#define CONFIG_MUSE_GADGET_BLE_AUDIO 0\n"
                "#define CONFIG_IDF_FIRMWARE_CHIP_ID 9\n"
                '#define CONFIG_HOMEHUB_BLE_PRODUCT_CODE ""\n'
                '#define CONFIG_MUSE_BOARD_ID "waveshare_s3_175c"\n'
                f"#define MUSE_DEVICE_MODEL_HASH {model_hash}\n"
            )
            (tmp / "esp_log.h").write_text(
                "#include <stdio.h>\n"
                "#define ESP_LOGI(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)\n"
                "#define ESP_LOGW ESP_LOGI\n"
                "#define ESP_LOGE ESP_LOGI\n"
            )
            (tmp / "mbedtls").mkdir()
            (tmp / "mbedtls/md.h").write_text(mbedtls_fake)
            (tmp / "harness.c").write_text(harness)
            out = _compile_and_run(
                [
                    ROOT / "main/ota.c",
                    ROOT / "components/muse_image_id/muse_image_id.c",
                    tmp / "harness.c",
                ],
                [tmp, ROOT / "tests/link_fakes", ROOT / "main", ROOT / "components/muse_image_id/include"],
                tmp,
                "pam_ota_engine_test",
            )
            self.assertIn("pam_ota_engine_gate passed", out)

    def test_app_callers_stay_gated(self) -> None:
        app = (ROOT / "main/app.c").read_text()
        self.assertEqual(app.count("ota_start_pinned("), 0)
        self.assertEqual(app.count("ota_start("), 1)
        self.assertEqual(app.count("ota_start_or_restart("), 1)
        self.assertIn("if (!ota_is_enabled()) return false;", app)
        self.assertIn("ota_wifi_refused() || !ota_is_enabled() ? \"ota_skipped\"", app)
        cfg = (ROOT / "devices/sdkconfig.pam-puck").read_text()
        self.assertIn("# CONFIG_HOMEHUB_OTA_ENABLED is not set", cfg)
        self.assertIn("CONFIG_MUSE_PAM_OTA=y", cfg)


if __name__ == "__main__":
    unittest.main()
