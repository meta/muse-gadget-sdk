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
/* A BLE-only gadget's bonds on ESP-IDF's own bond store, on the host (tests/test_mg_ble.py, BondsOnTheHostsStore).
 *
 * Linked with NimBLE's ble_store.c, ble_store_util.c, ble_store_config.c and ble_store_nvs.c as ESP-IDF ships them.
 * The test takes from the sources, as text, what can't be linked whole: the security manager's own use of the
 * store (ble_sm.c: the capacity check at a Pairing Request, the repeat-pairing check and the key writes that end a
 * pairing; ble_sm_store.inc) and mg_ble.c's bond policy (bond_policy.inc, bond_gap.inc). What is left is here: one
 * link, the controller's resolving list, and an NVS kept in a file.
 *
 * One run is one boot: a restart is a new process over the same NVS file, so nothing in RAM outlives it. Its
 * arguments are the NVS file and then what happens, in order:
 *   boot                    the firmware's start: mg_ble_configure_host, the host's start (which loads the store
 *                           again and restores the resolving list), then mg_ble_host_synced
 *   connect:X[:proven][:id] phone X connects on a resolvable private address (on its identity address with :id);
 *                           proven: its token proof matched
 *   pair[:nobond][:as=V]    its Pairing Request, through to the key writes; :as=V distributes V's identity address
 *   subscribe:H             a bonded phone's CCCD write for handle H
 *   unpair:X                another part of the firmware forgets X's bond (ble_store_util_delete_peer)
 *   dump                    the bonds in RAM and in NVS: each phone's letter and the number of the pairing its
 *                           keys came from, our keys for it and then its own
 *   nvs:full-after:N        NVS takes N more new records, then has no room
 *   nvs:fail-write:N        the next N NVS writes fail
 *   nvs:fail-read:KEY:N     the next N reads of that NVS key fail
 *   nvs:fail-erase:PREFIX   erasing keys that start with PREFIX fails
 *   nvs:ok                  NVS works again
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host/ble_hs.h"
#include "ble_hs_priv.h"
#include "esp_log.h"
#include "nvs.h"

#define CONN 7

static void fail(const char *what)
{
    printf("HARNESS: %s\n", what);
    exit(2);
}

/* ---- NVS, in a file ---- */

static struct {
    char ns[16];
    char key[16];
    size_t len;
    uint8_t data[192];
} s_nvs[160];
static int s_nnvs;
static const char *s_nvs_path;
static char s_open[8][16];
static int s_room = -1;   /* new records NVS still takes; -1: no limit */
static int s_write_fails;
static char s_read_fail_key[16];
static int s_read_fails;
static char s_erase_fail_prefix[16];

static void nvs_load(void)
{
    FILE *f = fopen(s_nvs_path, "r");
    if (!f) {
        return;
    }
    char hex[2 * sizeof(s_nvs[0].data) + 1];
    while (s_nnvs < (int)(sizeof(s_nvs) / sizeof(s_nvs[0])) &&
           fscanf(f, "%15s %15s %384s", s_nvs[s_nnvs].ns, s_nvs[s_nnvs].key, hex) == 3) {
        s_nvs[s_nnvs].len = strlen(hex) / 2;
        for (size_t i = 0; i < s_nvs[s_nnvs].len; i++) {
            unsigned byte = 0;
            sscanf(hex + 2 * i, "%2x", &byte);
            s_nvs[s_nnvs].data[i] = (uint8_t)byte;
        }
        s_nnvs++;
    }
    fclose(f);
}

static void nvs_save(void)
{
    FILE *f = fopen(s_nvs_path, "w");
    if (!f) {
        fail("can't write the NVS file");
    }
    for (int i = 0; i < s_nnvs; i++) {
        fprintf(f, "%s %s ", s_nvs[i].ns, s_nvs[i].key);
        for (size_t b = 0; b < s_nvs[i].len; b++) {
            fprintf(f, "%02x", s_nvs[i].data[b]);
        }
        fprintf(f, "\n");
    }
    fclose(f);
}

static int nvs_find(const char *ns, const char *key)
{
    for (int i = 0; i < s_nnvs; i++) {
        if (strcmp(s_nvs[i].ns, ns) == 0 && (!key || strcmp(s_nvs[i].key, key) == 0)) {
            return i;
        }
    }
    return -1;
}

static void nvs_put(const char *ns, const char *key, const void *value, size_t len)
{
    int i = nvs_find(ns, key);
    if (i < 0) {
        if (s_nnvs == (int)(sizeof(s_nvs) / sizeof(s_nvs[0])) || len > sizeof(s_nvs[0].data)) {
            fail("the NVS file is too small");
        }
        i = s_nnvs++;
        snprintf(s_nvs[i].ns, sizeof(s_nvs[i].ns), "%s", ns);
        snprintf(s_nvs[i].key, sizeof(s_nvs[i].key), "%s", key);
    }
    memcpy(s_nvs[i].data, value, len);
    s_nvs[i].len = len;
    nvs_save();
}

/* As ESP-IDF's: a namespace nothing was written to can't be opened for reading. */
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    if (mode == NVS_READONLY && nvs_find(name, NULL) < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    for (uint32_t h = 0; h < sizeof(s_open) / sizeof(s_open[0]); h++) {
        if (!s_open[h][0]) {
            snprintf(s_open[h], sizeof(s_open[h]), "%s", name);
            *out = h + 1;
            return ESP_OK;
        }
    }
    fail("an NVS handle was never closed");
    return ESP_FAIL;
}

void nvs_close(nvs_handle_t h)
{
    s_open[h - 1][0] = 0;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    if (s_read_fails > 0 && strcmp(key, s_read_fail_key) == 0) {
        s_read_fails--;
        return ESP_FAIL;
    }
    int i = nvs_find(s_open[h - 1], key);
    if (i < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (out) {
        if (*len < s_nvs[i].len) {
            return ESP_ERR_NVS_INVALID_LENGTH;
        }
        memcpy(out, s_nvs[i].data, s_nvs[i].len);
    }
    *len = s_nvs[i].len;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t len)
{
    if (s_write_fails > 0) {
        s_write_fails--;
        return ESP_FAIL;
    }
    if (nvs_find(s_open[h - 1], key) < 0) {
        if (s_room == 0) {
            return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
        }
        if (s_room > 0) {
            s_room--;
        }
    }
    nvs_put(s_open[h - 1], key, value, len);
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    if (s_erase_fail_prefix[0] && strncmp(key, s_erase_fail_prefix, strlen(s_erase_fail_prefix)) == 0) {
        return ESP_FAIL;
    }
    int i = nvs_find(s_open[h - 1], key);
    if (i < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    memmove(&s_nvs[i], &s_nvs[i + 1], sizeof(s_nvs[0]) * (size_t)(s_nnvs - i - 1));
    s_nnvs--;
    nvs_save();
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    return ESP_OK;
}

/* ---- the host around the store ---- */

struct ble_hs_cfg ble_hs_cfg;

/* The host's lock doesn't nest: taking it twice (a store call from inside a store callback) hangs the host task. */
static bool s_locked;

void ble_hs_lock(void)
{
    if (s_locked) {
        fail("the host lock taken twice");
    }
    s_locked = true;
}

void ble_hs_unlock(void)
{
    s_locked = false;
}

int ble_hs_locked_by_cur_task(void)
{
    return s_locked;
}

void ble_hs_log_flat_buf(const void *data, int len)
{
    (void)data;
    (void)len;
}

/* The store's tables are on the heap (CONFIG_BT_NIMBLE_STATIC_TO_DYNAMIC). */
void *nimble_mem_calloc(size_t n, size_t size)
{
    return calloc(n, size);
}

void nimble_mem_free(void *ptr)
{
    free(ptr);
}

/* ble_store_util_status_rr's evictions: the policy under test never asks for one. */
int ble_gap_unpair_oldest_peer(void)
{
    fail("a bond evicted");
    return BLE_HS_ENOTSUP;
}

int ble_gap_unpair_oldest_except(const ble_addr_t *peer_addr)
{
    (void)peer_addr;
    return ble_gap_unpair_oldest_peer();
}

/* The controller's resolving list: the identities whose resolvable private addresses it resolves, each by the IRK
 * its bond holds (ble_hs_misc_restore_irks at the host's start, ble_store_write_peer_sec at a bond's write). */
static struct {
    ble_addr_t addr;
    uint8_t irk[16];
} s_rl[8];
static int s_nrl;

int ble_hs_pvcy_remove_entry(uint8_t addr_type, const uint8_t *addr)
{
    for (int i = 0; i < s_nrl; i++) {
        if (s_rl[i].addr.type == addr_type && memcmp(s_rl[i].addr.val, addr, 6) == 0) {
            memmove(&s_rl[i], &s_rl[i + 1], sizeof(s_rl[0]) * (size_t)(s_nrl - i - 1));
            s_nrl--;
            return 0;
        }
    }
    return BLE_HS_ENOENT;
}

int ble_hs_pvcy_add_entry(const uint8_t *addr, uint8_t addr_type, const uint8_t *irk)
{
    (void)ble_hs_pvcy_remove_entry(addr_type, addr);
    if (s_nrl == (int)(sizeof(s_rl) / sizeof(s_rl[0]))) {
        return BLE_HS_ENOMEM;
    }
    s_rl[s_nrl].addr.type = addr_type;
    memcpy(s_rl[s_nrl].addr.val, addr, 6);
    memcpy(s_rl[s_nrl].irk, irk, 16);
    s_nrl++;
    return 0;
}

int ble_hs_pvcy_replace_entry(const uint8_t *addr, uint8_t addr_type, const uint8_t *irk)
{
    return ble_hs_pvcy_add_entry(addr, addr_type, irk);
}

static int restore_one_irk(int obj_type, union ble_store_value *val, void *cookie)
{
    (void)obj_type;
    (void)cookie;
    if (val->sec.irk_present) {
        (void)ble_hs_pvcy_add_entry(val->sec.peer_addr.val, val->sec.peer_addr.type, val->sec.irk);
    }
    return 0;
}

/* The one link (CONFIG_BT_NIMBLE_MAX_CONNECTIONS 1) and its phone. */
static struct ble_hs_conn s_link;
static bool s_connected;
static char s_phone;

struct ble_hs_conn *ble_hs_conn_find(uint16_t conn_handle)
{
    return s_connected && conn_handle == CONN ? &s_link : NULL;
}

/* For ble_store_write_peer_sec, which holds a connected phone's resolving-list entry back until it disconnects:
 * the list changes at once here, so a phone's next connection finds what its bond's write left. */
struct ble_hs_conn *ble_hs_conn_find_by_addr(const ble_addr_t *addr)
{
    (void)addr;
    return NULL;
}

uint8_t ble_hs_misc_peer_addr_type_to_id(uint8_t peer_addr_type)
{
    return peer_addr_type == BLE_ADDR_PUBLIC || peer_addr_type == BLE_ADDR_PUBLIC_ID ? BLE_ADDR_PUBLIC
                                                                                       : BLE_ADDR_RANDOM;
}

int ble_gap_conn_find(uint16_t handle, struct ble_gap_conn_desc *out_desc)
{
    if (!ble_hs_conn_find(handle)) {
        return BLE_HS_ENOTCONN;
    }
    memset(out_desc, 0, sizeof(*out_desc));
    out_desc->conn_handle = handle;
    out_desc->peer_id_addr = s_link.bhc_peer_addr;
    out_desc->peer_id_addr.type = ble_hs_misc_peer_addr_type_to_id(s_link.bhc_peer_addr.type);
    return 0;
}

void ble_gap_identity_event(uint16_t conn_handle, const ble_addr_t *peer_id_addr)
{
    (void)conn_handle;
    (void)peer_id_addr;
}

/* The pairing in hand isn't in the security manager's list yet at its capacity check (ble_sm_pair_req_rx). */
int ble_sm_num_procs(void)
{
    return 0;
}

/* ---- the gadget's side: mg_ble.c's bond policy ---- */

typedef struct {
    int unused;
} mg_proto_t;
static mg_proto_t s_proto;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static bool s_owner;   /* mg_proto_owner_ok: this connection may change the gadget */
static const char *TAG = "mg.ble";

static void mg_lock(void)
{
}

static void mg_unlock(void)
{
}

static bool mg_proto_owner_ok(const mg_proto_t *p)
{
    (void)p;
    return s_owner;
}

#include "bond_policy.inc"

static int gap(struct ble_gap_event *ev)
{
#include "bond_gap.inc"
    return 0;
}

int ble_gap_repeat_pairing_event(const struct ble_gap_repeat_pairing *rp)
{
    struct ble_gap_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = BLE_GAP_EVENT_REPEAT_PAIRING;
    ev.repeat_pairing = *rp;
    return gap(&ev);
}

/* ---- the security manager's use of the store, from ble_sm.c ---- */

#include "ble_sm_store.inc"

/* ---- phones ---- */

/* Phone X: a static random identity address, an IRK of its own and, unless it connects on its identity address, a
 * resolvable private address the controller resolves only with that IRK. */
static ble_addr_t identity_of(char name)
{
    ble_addr_t a = { BLE_ADDR_RANDOM, { (uint8_t)name, 0x10, 0x20, 0x30, 0x40, 0xc0 } };
    return a;
}

static void phone_connect(char name, bool proven, bool on_identity)
{
    memset(&s_link, 0, sizeof(s_link));
    s_link.bhc_handle = CONN;
    s_link.bhc_connect_delivered = 1;
    s_link.bhc_peer_rpa_addr.type = BLE_ADDR_RANDOM;
    if (on_identity) {
        s_link.bhc_peer_addr = identity_of(name);
    } else {
        ble_addr_t rpa = { BLE_ADDR_RANDOM, { (uint8_t)(name | 0x20), 0x01, 0x02, 0x03, 0x04, 0x40 } };
        s_link.bhc_peer_addr = rpa;
        for (int i = 0; i < s_nrl; i++) {
            if (s_rl[i].irk[0] == (uint8_t)name) {   /* resolved: the identity, and the address it came on */
                s_link.bhc_peer_addr = s_rl[i].addr;
                s_link.bhc_peer_addr.type = s_rl[i].addr.type == BLE_ADDR_PUBLIC ? BLE_ADDR_PUBLIC_ID
                                                                                  : BLE_ADDR_RANDOM_ID;
                s_link.bhc_peer_rpa_addr = rpa;
            }
        }
    }
    s_connected = true;
    s_phone = name;
    s_conn = CONN;
    s_owner = proven;
    struct ble_gap_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = BLE_GAP_EVENT_CONNECT;
    ev.connect.conn_handle = CONN;
    (void)gap(&ev);
}

/* The number of the next pairing, kept across restarts beside the store. */
static uint8_t next_pairing(void)
{
    int i = nvs_find("harness", "pairings");
    uint8_t n = (uint8_t)((i < 0 ? 0 : s_nvs[i].data[0]) + 1);
    nvs_put("harness", "pairings", &n, 1);
    return n;
}

/* A Pairing Request (ble_sm_pair_req_rx): the capacity check (a refusal is Pairing Failed), the repeat-pairing
 * check (anything but a retry that finds the bond gone ignores the request), then an LE Secure Connections pairing
 * whose keys, when both sides bond, ble_sm_persist_keys writes under the identity address the phone distributed. */
static const char *phone_pair(bool wants_bond, char as)
{
    if (ble_sm_chk_store_overflow(CONN) != 0) {
        return "refused";
    }
    struct ble_sm_proc proc;
    memset(&proc, 0, sizeof(proc));
    proc.conn_handle = CONN;
    proc.key_size = 16;
    proc.flags = BLE_SM_PROC_F_SC;
    if (wants_bond && ble_hs_cfg.sm_bonding) {
        proc.flags |= BLE_SM_PROC_F_BONDING;
    }
    if (ble_sm_chk_repeat_pairing(CONN, proc.flags, proc.key_size) != 0) {
        return "ignored";
    }
    uint8_t pairing = next_pairing();
    ble_addr_t identity = identity_of(as);
    struct ble_sm_keys *keys[] = { &proc.our_keys, &proc.peer_keys };
    for (int k = 0; k < 2; k++) {
        keys[k]->ltk_valid = 1;   /* the one key both sides derived */
        keys[k]->ediv_rand_valid = 1;
        keys[k]->key_size = 16;
        keys[k]->ltk[0] = pairing;
        keys[k]->irk_valid = 1;
        keys[k]->addr_valid = 1;
    }
    proc.our_keys.irk[0] = 0xee;
    proc.peer_keys.irk[0] = (uint8_t)s_phone;
    proc.peer_keys.addr_type = identity.type;
    memcpy(proc.peer_keys.addr, identity.val, sizeof(identity.val));
    if (proc.flags & BLE_SM_PROC_F_BONDING) {
        ble_sm_persist_keys(&proc);
    }
    return "paired";
}

/* ---- what the test reads ---- */

static void show_sec(const struct ble_store_value_sec *sec)
{
    printf(" %c%u", sec->peer_addr.val[0], sec->ltk[0]);
}

static void dump(void)
{
    static const char *const side[] = { "ours", "theirs" };
    static const char *const family[] = { "our_sec", "peer_sec" };
    printf("ram:");
    for (int t = 0; t < 2; t++) {
        printf("%s %s", t ? " |" : "", side[t]);
        struct ble_store_key_sec key;
        struct ble_store_value_sec sec;
        memset(&key, 0, sizeof(key));
        while ((t ? ble_store_read_peer_sec : ble_store_read_our_sec)(&key, &sec) == 0) {
            show_sec(&sec);
            key.idx++;
        }
    }
    printf("\nnvs:");
    for (int t = 0; t < 2; t++) {
        printf("%s %s", t ? " |" : "", side[t]);
        for (int n = 1; n <= MYNEWT_VAL(BLE_STORE_MAX_BONDS); n++) {
            char key[16];
            snprintf(key, sizeof(key), "%s_%d", family[t], n);
            int i = nvs_find("nimble_bond", key);
            if (i >= 0) {
                struct ble_store_value_sec sec;
                memcpy(&sec, s_nvs[i].data, sizeof(sec));
                show_sec(&sec);
            }
        }
    }
    printf("\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fail("usage: bond_store_harness NVS-FILE WHAT...");
    }
    s_nvs_path = argv[1];
    nvs_load();
    for (int a = 2; a < argc; a++) {
        char *what = argv[a];
        if (strcmp(what, "boot") == 0) {
            mg_ble_configure_host();
            ble_store_config_init();   /* the host's start loads the store again (ble_hs_pvcy_set_default_irk) */
            (void)ble_store_iterate(BLE_STORE_OBJ_TYPE_PEER_SEC, restore_one_irk, NULL);
            mg_ble_host_synced();      /* the BLE server's sync, before anything is advertised */
        } else if (strncmp(what, "connect:", 8) == 0) {
            phone_connect(what[8], strstr(what, ":proven") != NULL, strstr(what, ":id") != NULL);
        } else if (strncmp(what, "pair", 4) == 0) {
            const char *as = strstr(what, ":as=");
            printf("%c pairs%s: %s\n", s_phone, as ? " under another identity" : "",
                   phone_pair(strstr(what, ":nobond") == NULL, as ? as[4] : s_phone));
        } else if (strncmp(what, "subscribe:", 10) == 0) {
            struct ble_gap_conn_desc d;
            if (ble_gap_conn_find(CONN, &d) != 0) {
                fail("subscribe without a link");
            }
            struct ble_store_value_cccd cccd;
            memset(&cccd, 0, sizeof(cccd));
            cccd.peer_addr = d.peer_id_addr;
            cccd.chr_val_handle = (uint16_t)atoi(what + 10);
            cccd.flags = 1;
            printf("%c subscribes: rc %d\n", s_phone, ble_store_write_cccd(&cccd));
        } else if (strncmp(what, "unpair:", 7) == 0) {
            ble_addr_t identity = identity_of(what[7]);
            printf("unpair %c: rc %d\n", what[7], ble_store_util_delete_peer(&identity));
        } else if (strcmp(what, "dump") == 0) {
            dump();
        } else if (strncmp(what, "nvs:full-after:", 15) == 0) {
            s_room = atoi(what + 15);
        } else if (strncmp(what, "nvs:fail-write:", 15) == 0) {
            s_write_fails = atoi(what + 15);
        } else if (strncmp(what, "nvs:fail-read:", 14) == 0) {
            char *n = strrchr(what, ':');
            snprintf(s_read_fail_key, sizeof(s_read_fail_key), "%.*s", (int)(n - (what + 14)), what + 14);
            s_read_fails = atoi(n + 1);
        } else if (strncmp(what, "nvs:fail-erase:", 15) == 0) {
            snprintf(s_erase_fail_prefix, sizeof(s_erase_fail_prefix), "%s", what + 15);
        } else if (strcmp(what, "nvs:ok") == 0) {
            s_room = -1;
            s_write_fails = s_read_fails = 0;
            s_erase_fail_prefix[0] = 0;
        } else {
            fail(what);
        }
    }
    return 0;
}
