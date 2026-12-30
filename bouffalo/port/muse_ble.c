#include "muse_target.h"
#include "muse_platform.h"
#include "link_pairing.h"
#include "muse_pairing_button.h"
#include "muse_cloud.h"
#include "task.h"
#include "queue.h"
#include "bluetooth.h"
#include "conn.h"
#include "gatt.h"
#include "bt_uuid.h"
#include "hci_driver.h"
#include "btble_lib_api.h"
#include "btblecontroller_port.h"
#include "mbedtls/platform_util.h"
#include "private_config.h"
#include "wifi_mgmr_ext.h"
#include <string.h>
#include <stdlib.h>
#include <errno.h>

/* The controller library enables PDS support, but this always-awake AP
 * application never initializes or hands ownership to LPFW. The SDK's weak
 * RX ppm hooks dereference retained LPFW pointers on the first connection.
 * Keep those optional sleep-clock estimates unavailable until LPFW support
 * is implemented here. These hooks run in interrupt context: do not block. */
uint64_t btblecontroller_lp_rtc_get_us(void)
{
    return 0;
}
void btblecontroller_lp_rx_ppm_update(uint8_t link_id, uint16_t evt_cnt, uint16_t interval,
                                      uint8_t rate, uint64_t rx_rtc_hus, int64_t age_hus)
{
    (void)link_id;
    (void)evt_cnt;
    (void)interval;
    (void)rate;
    (void)rx_rtc_hus;
    (void)age_hus;
}
void btblecontroller_lp_rx_ppm_reset(uint8_t link_id)
{
    (void)link_id;
}
bool btblecontroller_lp_rx_ppm_ready(uint8_t link_id, uint16_t interval, uint8_t rate)
{
    (void)link_id;
    (void)interval;
    (void)rate;
    return false;
}

#define RX_MAX 8192
/* Bluetooth stack errno ABI, from its bt_errno.h (picolibc differs). */
#define MUSE_BT_EALREADY 69
/* UUID bytes are little endian, exactly as the official SDK. */
static struct bt_uuid_128 svc_uuid = BT_UUID_INIT_128(
    0x0c, 0x24, 0x5f, 0xcf, 0x4e, 0x31, 0x46, 0x8b, 0xcf, 0x46, 0xea, 0x38, 0x1c, 0x3d, 0xdd, 0x7f);
static struct bt_uuid_128 rx_uuid = BT_UUID_INIT_128(
    0x01, 0x9b, 0x8f, 0x5e, 0x2d, 0x3c, 0xf0, 0xa1, 0x6e, 0x4a, 0xa2, 0x28, 0x29, 0x30, 0x59, 0x4d);
static struct bt_uuid_128 tx_uuid = BT_UUID_INIT_128(
    0x6c, 0x5b, 0x4a, 0x3f, 0x2e, 0x1d, 0x0a, 0x8f, 0x9c, 0x4e, 0x2b, 0x7b, 0xca, 0xc4, 0x5d, 0xd7);
static struct bt_conn *active;
static bool subscribed;
static char last_status[64] = "idle";
static SemaphoreHandle_t status_lock;
/* Application reassembly only; controller/HCI and DMA buffers stay in SDK RAM.
 * Initialize explicitly before enabling BLE: .psram_noinit is not boot-cleared. */
static char rx_buf[RX_MAX + 1] __attribute__((section(".psram_noinit"), aligned(64)));
static size_t rx_len;
static unsigned rx_total, rx_next;
/* ATT fragments are separate from Muse 0xfe application fragments. */
static uint8_t att_rx_buf[RX_MAX] __attribute__((section(".psram_noinit"), aligned(64)));
static size_t att_prepared, att_received;
static void att_rx_reset(void)
{
    mbedtls_platform_zeroize(att_rx_buf, sizeof(att_rx_buf));
    att_prepared = att_received = 0;
}
static QueueHandle_t commands;
/* Connection callbacks use tx_lock. Only senders take notify_lock. */
static SemaphoreHandle_t tx_lock, notify_lock;
static SemaphoreHandle_t scan_done;
static uint32_t connection_generation;
static bool setup_complete, advertising_update;
static void update_advertising(void);
typedef struct {
    char *json;
    uint32_t generation;
} message_t;
static void send_json(const char *json);
static int rx_message_write(const void *data, u16_t len)
{
    const uint8_t *bytes = data;
    if (len >= 3 && bytes[0] == 0xfe) {
        if (bytes[1] == 0) {
            rx_len = 0;
            rx_next = 0;
            rx_total = bytes[2];
            printf("MUSE BLE_RX_BEGIN fragments=%u\r\n", rx_total);
        }
        if (!bytes[2] || bytes[2] != rx_total || bytes[1] != rx_next || bytes[1] >= rx_total ||
            rx_len + len - 3 > RX_MAX) {
            printf("MUSE BLE_RX_REJECT index=%u expected=%u total=%u bytes=%u\r\n", bytes[1],
                   rx_next, bytes[2], (unsigned)(rx_len + len - 3));
            rx_len = rx_total = rx_next = 0;
            return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
        }
        memcpy(rx_buf + rx_len, bytes + 3, len - 3);
        rx_len += len - 3;
        rx_next++;
        if (rx_next < rx_total)
            return len;
    } else {
        if (len > RX_MAX)
            return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
        memcpy(rx_buf, data, len);
        rx_len = len;
    }
    printf("MUSE BLE_RX_COMPLETE bytes=%u\r\n", (unsigned)rx_len);
    rx_buf[rx_len] = 0;
    message_t msg = {.json = malloc(rx_len + 1), .generation = __atomic_load_n(&connection_generation, __ATOMIC_RELAXED)};
    if (!msg.json) {
        printf("MUSE BLE_RX_REJECT allocation\r\n");
        return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
    }
    memcpy(msg.json, rx_buf, rx_len + 1);
    rx_len = rx_total = rx_next = 0;
    if (xQueueSend(commands, &msg, 0) != pdPASS) {
        printf("MUSE BLE_RX_REJECT queue_full\r\n");
        free(msg.json);
        return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
    }
    return len;
}
/* Prepare validates only. Execute copies committed fragments and dispatches
 * once the entire value is available. Cancel never invokes Execute callbacks. */
static int rx_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *data,
                    u16_t len, u16_t offset, u8_t flags)
{
    (void)conn;
    (void)attr;
    if (flags & BT_GATT_WRITE_FLAG_PREPARE) {
        if (!offset)
            att_rx_reset();
        if (offset != att_prepared || (size_t)offset + len > RX_MAX || !len) {
            att_rx_reset();
            return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
        }
        att_prepared += len;
        printf("MUSE BLE_ATT_PREPARE offset=%u bytes=%u total=%u\r\n", offset, len,
               (unsigned)att_prepared);
        return 0;
    }
    if (flags & BT_GATT_WRITE_FLAG_EXECUTE) {
        if (!att_prepared || offset != att_received || (size_t)offset + len > att_prepared) {
            att_rx_reset();
            return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
        }
        memcpy(att_rx_buf + offset, data, len);
        att_received += len;
        if (att_received < att_prepared)
            return len;
        printf("MUSE BLE_ATT_EXECUTE bytes=%u\r\n", (unsigned)att_received);
        int result = rx_message_write(att_rx_buf, (u16_t)att_received);
        att_rx_reset();
        return result < 0 ? result : len;
    }
    att_rx_reset();
    if (offset)
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    return rx_message_write(data, len);
}
static void cache_status(const char *status)
{
    xSemaphoreTake(status_lock, portMAX_DELAY);
    snprintf(last_status, sizeof(last_status), "%s", status);
    xSemaphoreGive(status_lock);
}
static ssize_t tx_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, u16_t len,
                       u16_t offset)
{
    xSemaphoreTake(status_lock, portMAX_DELAY);
    ssize_t result =
        bt_gatt_attr_read(conn, attr, buf, len, offset, last_status, strlen(last_status));
    xSemaphoreGive(status_lock);
    printf("MUSE BLE_TX_READ offset=%u bytes=%d\r\n", offset, (int)result);
    return result;
}
static void ccc_changed(const struct bt_gatt_attr *attr, u16_t val)
{
    const bool enabled = val == BT_GATT_CCC_NOTIFY;
    __atomic_store_n(&subscribed, enabled, __ATOMIC_RELAXED);
    printf("MUSE BLE_SUBSCRIBED enabled=%d value=%u\r\n", enabled, val);
}
static struct bt_gatt_attr attrs[] = {
    BT_GATT_PRIMARY_SERVICE(&svc_uuid),
    BT_GATT_CHARACTERISTIC(&rx_uuid.uuid, BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
                           BT_GATT_PERM_WRITE | BT_GATT_PERM_PREPARE_WRITE, NULL, rx_write, NULL),
    BT_GATT_CHARACTERISTIC(&tx_uuid.uuid, BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ, tx_read, NULL, NULL),
    BT_GATT_CCC(ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE)};
static struct bt_gatt_service service = BT_GATT_SERVICE(attrs);
static struct bt_conn *notify_connection(uint32_t record)
{
    xSemaphoreTake(tx_lock, portMAX_DELAY);
    struct bt_conn *conn = active && __atomic_load_n(&subscribed, __ATOMIC_RELAXED) &&
                                   (!record || link_pairing_record_session_is_current(record))
                               ? bt_conn_ref(active)
                               : NULL;
    xSemaphoreGive(tx_lock);
    return conn;
}

enum { NOTIFY_PACKET_LIMIT = 160, NOTIFY_CHUNK_LIMIT = 255 };
static size_t notify_chunk_size(unsigned mtu)
{
    size_t packet = mtu > 3 ? mtu - 3 : 0;
    if (packet > NOTIFY_PACKET_LIMIT)
        packet = NOTIFY_PACKET_LIMIT;
    return packet > 3 ? packet - 3 : 0;
}

/* Call with notify_lock held so fragments and encrypted record counters stay ordered. */
static void notify_connected(struct bt_conn *conn, unsigned mtu, const char *json, uint32_t record)
{
    size_t usable = notify_chunk_size(mtu);
    size_t n = strlen(json);
    if (usable && n <= usable * NOTIFY_CHUNK_LIMIT) {
        size_t total = (n + usable - 1) / usable;
        printf("MUSE BLE_TX bytes=%u chunks=%u mtu=%u\r\n", (unsigned)n, (unsigned)total, mtu);
        size_t i;
        for (i = 0; i < total; i++) {
            if (record && !link_pairing_record_session_is_current(record))
                break;
            uint8_t buf[NOTIFY_PACKET_LIMIT] = {0xfe, (uint8_t)i, (uint8_t)total};
            size_t count = n - i * usable;
            if (count > usable)
                count = usable;
            memcpy(buf + 3, json + i * usable, count);
            int ret = bt_gatt_notify(conn, &attrs[4], buf, count + 3);
            if (ret) {
                printf("MUSE BLE_NOTIFY_FAILED %d\r\n", ret);
                bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
                break;
            }
            if (i + 1 < total)
                vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (i == total)
            printf("MUSE BLE_TX_QUEUED chunks=%u\r\n", (unsigned)total);
    }
}

static void notify_json(const char *json, uint32_t record)
{
    struct bt_conn *conn = notify_connection(record);
    if (!conn) {
        printf("MUSE BLE_TX_SKIPPED no current subscription\r\n");
        return;
    }
    notify_connected(conn, bt_gatt_get_mtu(conn), json, record);
    bt_conn_unref(conn);
}
static void send_json(const char *json)
{
    xSemaphoreTake(notify_lock, portMAX_DELAY);
    notify_json(json, 0);
    xSemaphoreGive(notify_lock);
}
static void send_status(const char *status, uint32_t generation)
{
    printf("MUSE BLE_STATUS %s\r\n", status);
    xSemaphoreTake(notify_lock, portMAX_DELAY);
    uint32_t record = 0;
    char *json = link_pairing_encrypt_status(status, generation, &record);
    if (json) {
        cache_status("encrypted_status");
        notify_json(json, record);
        free(json);
    } else if (!generation && (!strcmp(status, "error_encryption_required") ||
                               !strcmp(status, "error_pairing_invalid_hello") ||
                               !strcmp(status, "error_pairing_decrypt") ||
                               !strcmp(status, "error_pairing_unavailable"))) {
        cache_status(status);
        notify_json(status, 0);
    }
    xSemaphoreGive(notify_lock);
}
void muse_ble_pairing_status(const char *status, uint32_t generation)
{
    send_status(status, generation);
}
static void disconnect_active(void)
{
    xSemaphoreTake(tx_lock, portMAX_DELAY);
    struct bt_conn *conn = active ? bt_conn_ref(active) : NULL;
    xSemaphoreGive(tx_lock);
    if (conn) {
        bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
        bt_conn_unref(conn);
    }
}
void muse_ble_setup_complete(void)
{
    __atomic_store_n(&setup_complete, true, __ATOMIC_RELEASE);
    __atomic_store_n(&advertising_update, true, __ATOMIC_RELEASE);
    printf("MUSE SETUP_COMPLETE\r\n");
}
void muse_ble_setup_clear(void)
{
    __atomic_store_n(&setup_complete, false, __ATOMIC_RELEASE);
    if (tx_lock)
        disconnect_active();
    __atomic_store_n(&advertising_update, true, __ATOMIC_RELEASE);
}
static void secure_json_wipe(cJSON *json)
{
    for (cJSON *item = json; item; item = item->next) {
        if (item->valuestring)
            mbedtls_platform_zeroize(item->valuestring, strlen(item->valuestring));
        if (item->child)
            secure_json_wipe(item->child);
    }
}
void muse_pairing_confirm(void)
{
    (void)muse_pairing_confirm_generation(0);
}
bool muse_pairing_confirm_generation(uint32_t expected_generation)
{
    if (!tx_lock)
        return false;
    uint32_t previous =
        expected_generation ? expected_generation : link_pairing_session_generation();
    uint32_t generation = previous ? link_pairing_confirm_session(previous) : 0;
    if (!generation) {
        printf("MUSE NO_PENDING_CONFIRMATION\r\n");
        return false;
    }
    muse_pairing_button_confirmed(previous);
    send_status("pairing_confirmed", generation);
    printf("MUSE PAIRING_CONFIRMED\r\n");
    return true;
}
void muse_ble_wifi_scan_done(void)
{
    /* Wi-Fi event task only signals; BLE transmission can block. */
    if (scan_done)
        xSemaphoreGive(scan_done);
}
enum { MUSE_SCAN_NETWORK_LIMIT = 64, MUSE_SCAN_ITEM_LIMIT = 128 };

typedef struct {
    char ssid[33];
    int rssi;
    bool secure;
} muse_scan_network_t;

static int scan_rssi_compare(const void *a, const void *b)
{
    return ((const muse_scan_network_t *)b)->rssi - ((const muse_scan_network_t *)a)->rssi;
}

static bool collect_scan_channel(muse_scan_network_t *networks, unsigned *used, unsigned channel)
{
    uint32_t count = wifi_mgmr_sta_scanlist_nums_get();
    if (!count)
        return true;
    if (count > MUSE_SCAN_ITEM_LIMIT)
        count = MUSE_SCAN_ITEM_LIMIT;
    wifi_mgmr_scan_item_t *items = calloc(count, sizeof(*items));
    if (!items)
        return false;

    count = wifi_mgmr_sta_scanlist_dump(items, count);
    for (uint32_t i = 0; i < count; i++) {
        const wifi_mgmr_scan_item_t *item = &items[i];
        if (item->channel != channel || item->ssid_len <= 0 || item->ssid_len > 32)
            continue;

        char ssid[33] = {0};
        memcpy(ssid, item->ssid, item->ssid_len);
        if (!ssid[0])
            continue;

        unsigned slot = 0, weakest = 0;
        for (; slot < *used; slot++) {
            if (!strcmp(networks[slot].ssid, ssid))
                break;
            if (networks[slot].rssi < networks[weakest].rssi)
                weakest = slot;
        }
        if (slot < *used) {
            if (item->rssi <= networks[slot].rssi)
                continue;
        } else if (*used < MUSE_SCAN_NETWORK_LIMIT) {
            (*used)++;
        } else {
            slot = weakest;
            if (item->rssi <= networks[slot].rssi)
                continue;
        }
        memcpy(networks[slot].ssid, ssid, sizeof(ssid));
        networks[slot].rssi = item->rssi;
        networks[slot].secure = item->auth != WIFI_EVENT_BEACON_IND_AUTH_OPEN;
    }
    free(items);
    return true;
}

static void send_wifi_scan(void)
{
    uint32_t generation = link_pairing_session_generation();
    if (!generation || !muse_wifi_manager_ready)
        return;
        /* Keep BLE communication windows between channel dwells. The standalone
         * validation build also scans legal 5 GHz channels and reports them to
         * the App; the combo build retains its 2.4 GHz restriction. */
#if defined(CONFIG_MUSE_STANDALONE_DUAL_ANT) && CONFIG_MUSE_STANDALONE_DUAL_ANT
    const unsigned max_channel = 196, timeout_ms = 24000;
    const char *band = "dual-band";
#else
    const unsigned max_channel = 14, timeout_ms = 12000;
    const char *band = "2.4GHz";
#endif
    muse_scan_network_t *results = calloc(MUSE_SCAN_NETWORK_LIMIT, sizeof(*results));
    if (!results) {
        send_status("error_wifi_scan", generation);
        return;
    }
    unsigned count = 0;
    wifi_mgmr_scan_params_t params = {0};
    params.channels_cnt = 1;
    TickType_t start = xTaskGetTickCount();
    int ret = 0;
    bool completed = false;
    for (unsigned channel = 1; channel <= max_channel; channel++) {
        if (wifi_mgmr_channel_valid_check(channel))
            continue;
        if (link_pairing_session_generation() != generation)
            goto cleanup;
        while (xSemaphoreTake(scan_done, 0) == pdTRUE) {
        }
        params.channels[0] = channel;
        ret = wifi_mgmr_sta_scan(&params);
        completed = false;
        if (ret)
            break;
        while ((TickType_t)(xTaskGetTickCount() - start) < pdMS_TO_TICKS(timeout_ms)) {
            if (link_pairing_session_generation() != generation)
                goto cleanup;
            if (xSemaphoreTake(scan_done, pdMS_TO_TICKS(100)) == pdTRUE) {
                completed = true;
                break;
            }
        }
        if (!completed)
            break;
        /* The SDK clears its cache at the start of every explicit scan. */
        if (!collect_scan_channel(results, &count, channel)) {
            printf("MUSE WIFI_SCAN_FAILED allocation\r\n");
            if (link_pairing_session_generation() == generation)
                send_status("error_wifi_scan", generation);
            goto cleanup;
        }
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    if (link_pairing_session_generation() != generation || !link_pairing_session_confirmed())
        goto cleanup;
    if (!completed) {
        printf("MUSE WIFI_SCAN_FAILED start=%d timeout=%d\r\n", ret, !ret);
        send_status("error_wifi_scan", generation);
        goto cleanup;
    }

    qsort(results, count, sizeof(*results), scan_rssi_compare);
    cJSON *r = cJSON_CreateObject(), *networks = cJSON_CreateArray();
    if (!r || !networks) {
        cJSON_Delete(r);
        cJSON_Delete(networks);
        goto cleanup;
    }
    if (!cJSON_AddStringToObject(r, "type", "wifi_scan_result") ||
        !cJSON_AddItemToObject(r, "networks", networks)) {
        cJSON_Delete(networks);
        cJSON_Delete(r);
        goto cleanup;
    }
    xSemaphoreTake(notify_lock, portMAX_DELAY);
    struct bt_conn *conn = notify_connection(0);
    unsigned mtu = conn ? bt_gatt_get_mtu(conn) : 0;
    size_t capacity = notify_chunk_size(mtu) * NOTIFY_CHUNK_LIMIT;
    if (capacity > MUSE_JSON_PRINT_MAX)
        capacity = MUSE_JSON_PRINT_MAX;
    /* Reserve room for envelope fields, the session ID, counter and tag.
     * Padded base64 is an upper bound for the ciphertext field. */
    const size_t envelope_reserve = 160;
    size_t budget = capacity > envelope_reserve ? (capacity - envelope_reserve) / 4 * 3 : 0;
    char *plain = muse_json_print(r);
    size_t length = plain ? strlen(plain) : 0;
    free(plain);
    unsigned added = 0;
    for (unsigned i = 0; length && length <= budget && i < count; i++) {
        cJSON *net = cJSON_CreateObject();
        if (!net || !cJSON_AddStringToObject(net, "ssid", results[i].ssid) ||
            !cJSON_AddNumberToObject(net, "rssi", results[i].rssi) ||
            !cJSON_AddBoolToObject(net, "secure", results[i].secure)) {
            cJSON_Delete(net);
            break;
        }
        char *item = muse_json_print(net);
        size_t bytes = item ? strlen(item) + (added != 0) : 0;
        free(item);
        if (!bytes || bytes > budget - length || !cJSON_AddItemToArray(networks, net)) {
            cJSON_Delete(net);
            break;
        }
        length += bytes;
        added++;
    }
    plain = length && length <= budget ? muse_json_print(r) : NULL;
    uint32_t record;
    char *enc = plain ? link_pairing_encrypt_json(plain, generation, capacity, &record) : NULL;
    bool sent = enc != NULL;
    if (enc) {
        notify_connected(conn, mtu, enc, record);
        free(enc);
        printf("MUSE WIFI_SCAN_RESULT band=%s networks=%u\r\n", band, added);
    }
    if (conn)
        bt_conn_unref(conn);
    xSemaphoreGive(notify_lock);
    if (!sent) {
        printf("MUSE WIFI_SCAN_FAILED encoding\r\n");
        send_status("error_wifi_scan", generation);
    }
    free(plain);
    cJSON_Delete(r);
cleanup:
    free(results);
}
static void muse_ble_dispatch(const char *json, int decrypted)
{
    if (!tx_lock)
        return;
    if (!muse_json_depth_valid(json)) {
        printf("MUSE BLE_JSON_REJECT depth_or_size\r\n");
        return;
    }
    cJSON *root = muse_json_parse(json);
    if (!cJSON_IsObject(root)) {
        printf("MUSE BLE_JSON_REJECT invalid_object\r\n");
        cJSON_Delete(root);
        return;
    }
    cJSON *action = cJSON_GetObjectItemCaseSensitive(root, "action");
    const char *act = cJSON_IsString(action) ? action->valuestring : "";
    const char *known[] = {
        "get_device_info",         "get_version", "pairing_client_hello", "pairing_encrypted",
        "pairing_client_finished", "wifi_scan",   "provision_v2",         "unpair"};
    const char *shown = "unknown";
    for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++)
        if (!strcmp(act, known[i])) {
            shown = known[i];
            break;
        }
    printf("MUSE BLE_ACTION %s encrypted=%d\r\n", shown, decrypted);
    if (!decrypted && !strcmp(act, "get_device_info")) {
        cJSON *info = cJSON_CreateObject();
        cJSON_AddStringToObject(info, "type", "device_info");
        cJSON_AddStringToObject(info, "node_id", muse_node_id);
        cJSON_AddStringToObject(info, "version", MUSE_FIRMWARE_VERSION);
        cJSON_AddStringToObject(info, "build_sha", MUSE_PORT_BUILD_SHA);
        cJSON_AddBoolToObject(info, "network_ready", muse_wifi_ready);
        link_pairing_add_device_info(info);
        char *text = cJSON_PrintUnformatted(info);
        if (text) {
            send_json(text);
            free(text);
        }
        cJSON_Delete(info);
    } else if (!decrypted && !strcmp(act, "pairing_client_hello")) {
        char *reply = NULL;
        if (__atomic_load_n(&setup_complete, __ATOMIC_ACQUIRE)) {
            send_json("error_pairing_unavailable");
            cJSON_Delete(root);
            return;
        }
        const char *err = link_pairing_handle_client_hello(root, &reply);
        if (err)
            send_status(err, 0);
        else if (reply) {
            send_json(reply);
            free(reply);
        }
    } else if (!decrypted && !strcmp(act, "pairing_encrypted")) {
        char *plain = NULL;
        const char *err = link_pairing_decrypt_command(root, &plain);
        if (err) {
            send_status(err, 0);
            link_pairing_reset();
            disconnect_active();
        } else if (plain) {
            muse_ble_dispatch(plain, 1);
            mbedtls_platform_zeroize(plain, strlen(plain));
            free(plain);
        }
    } else if (decrypted && !strcmp(act, "pairing_client_finished")) {
        cJSON *only = root->child;
        uint32_t g = (only && !only->next) ? link_pairing_handle_client_finished() : 0;
        if (g) {
            send_status("confirm_required", g);
            if (link_pairing_arm_confirmation(g)) {
                muse_pairing_button_request(g);
                printf("MUSE CONFIRM_REQUIRED: short press BOOT on the device\r\n");
            }
        } else {
            send_status("error_pairing_decrypt", 0);
            link_pairing_reset();
        }
    } else if (!decrypted) {
        send_status("error_encryption_required", 0);
    } else if (!link_pairing_session_confirmed()) {
        send_status("error_pairing_confirm_required", 0);
    } else if (!strcmp(act, "wifi_scan")) {
        send_wifi_scan();
    } else if (!strcmp(act, "provision_v2")) {
        if (__atomic_load_n(&setup_complete, __ATOMIC_ACQUIRE))
            send_status("error_pairing_unavailable", 0);
        else {
            printf("MUSE PROVISION_V2_RECEIVED\r\n");
            muse_cloud_provision(root);
        }
    } else if (!strcmp(act, "unpair")) {
        muse_cloud_unpair();
    } else {
        send_status("error_unknown_action", 0);
    }
    if (decrypted)
        secure_json_wipe(root);
    cJSON_Delete(root);
}
static void command_task(void *arg)
{
    message_t msg;
    for (;;) {
        if (__atomic_exchange_n(&advertising_update, false, __ATOMIC_ACQ_REL))
            update_advertising();
        if (xQueueReceive(commands, &msg, pdMS_TO_TICKS(100)) != pdPASS)
            continue;
        if (msg.generation == __atomic_load_n(&connection_generation, __ATOMIC_RELAXED))
            muse_ble_dispatch(msg.json, 0);
        mbedtls_platform_zeroize(msg.json, strlen(msg.json));
        free(msg.json);
    }
}
static bool service_ready;
static void update_advertising(void)
{
    if (!__atomic_load_n(&service_ready, __ATOMIC_ACQUIRE))
        return;
    if (__atomic_load_n(&setup_complete, __ATOMIC_ACQUIRE)) {
        bt_le_adv_stop();
        return;
    }

    xSemaphoreTake(tx_lock, portMAX_DELAY);
    bool connected = active != NULL;
    xSemaphoreGive(tx_lock);
    if (connected)
        return;

    uint8_t flags = BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR;
    uint8_t manufacturer[] = {0xff, 0xff, 0x00};
    struct bt_data ad[] = {BT_DATA(BT_DATA_FLAGS, &flags, 1),
                           BT_DATA(BT_DATA_UUID128_ALL, svc_uuid.val, 16),
                           BT_DATA(BT_DATA_MANUFACTURER_DATA, manufacturer, sizeof(manufacturer))};
    struct bt_data sd[] = {
        BT_DATA(BT_DATA_NAME_COMPLETE, muse_device_name, strlen(muse_device_name))};
    const struct bt_le_adv_param *params =
        BT_LE_ADV_PARAM(BT_LE_ADV_OPT_CONNECTABLE | BT_LE_ADV_OPT_ONE_TIME,
                        BT_GAP_ADV_FAST_INT_MIN_2, BT_GAP_ADV_FAST_INT_MAX_2);
    int ret = bt_le_adv_start(params, ad, 3, sd, 1);
    if (ret != -MUSE_BT_EALREADY)
        printf("MUSE BLE_ADVERTISING ret=%d name=%s\r\n", ret, muse_device_name);
}
static void connected(struct bt_conn *conn, u8_t err)
{
    printf("MUSE BLE_CONNECT_COMPLETE error=%u\r\n", err);
    if (err)
        return;
    xSemaphoreTake(tx_lock, portMAX_DELAY);
    active = bt_conn_ref(conn);
    __atomic_store_n(&subscribed, false, __ATOMIC_RELAXED);
    __atomic_add_fetch(&connection_generation, 1, __ATOMIC_RELAXED);
    cache_status("idle");
    link_pairing_reset();
    xSemaphoreGive(tx_lock);
    printf("MUSE BLE_CONNECTED\r\n");
}
static void disconnected(struct bt_conn *conn, u8_t reason)
{
    xSemaphoreTake(tx_lock, portMAX_DELAY);
    if (active != conn) {
        xSemaphoreGive(tx_lock);
        return;
    }
    bt_conn_unref(active);
    active = NULL;
    __atomic_store_n(&subscribed, false, __ATOMIC_RELAXED);
    __atomic_add_fetch(&connection_generation, 1, __ATOMIC_RELAXED);
    rx_len = rx_total = rx_next = 0;
    att_rx_reset();
    link_pairing_reset();
    xSemaphoreGive(tx_lock);
    printf("MUSE BLE_DISCONNECTED reason=%u\r\n", reason);
    __atomic_store_n(&advertising_update, true, __ATOMIC_RELEASE);
}
static struct bt_conn_cb callbacks = {.connected = connected, .disconnected = disconnected};
static void enabled(int err)
{
    if (err) {
        printf("MUSE BLE_ENABLE_FAILED %d\r\n", err);
        return;
    }
    bt_conn_cb_register(&callbacks);
    int ret = bt_gatt_service_register(&service);
    printf("MUSE GATT_REGISTER ret=%d\r\n", ret);
    if (!ret) {
        __atomic_store_n(&service_ready, true, __ATOMIC_RELEASE);
        __atomic_store_n(&advertising_update, true, __ATOMIC_RELEASE);
    }
}
static void ble_init_task(void *arg)
{
    btble_controller_init(configMAX_PRIORITIES - 1);
    hci_driver_init();
    bt_enable(enabled);
    vTaskDelete(NULL);
}
void muse_ble_start(void)
{
    mbedtls_platform_zeroize(rx_buf, sizeof(rx_buf));
    att_rx_reset();
    static StaticTask_t command_tcb;
    static StackType_t command_stack[4096] __attribute__((section(".psram_noinit"), aligned(16)));
    tx_lock = xSemaphoreCreateMutex();
    notify_lock = xSemaphoreCreateMutex();
    status_lock = xSemaphoreCreateMutex();
    commands = xQueueCreate(8, sizeof(message_t));
    scan_done = xSemaphoreCreateBinary();
    configASSERT(tx_lock && notify_lock && status_lock && commands && scan_done);
    configASSERT(
        xTaskCreateStatic(command_task, "muse_pair", 4096, NULL, 5, command_stack, &command_tcb));
#if defined(BL616CL)
    static StaticTask_t ble_tcb;
    static StackType_t ble_stack[1024] __attribute__((section(".psram_noinit"), aligned(16)));
    configASSERT(xTaskCreateStatic(ble_init_task, "muse_ble", 1024, NULL, configMAX_PRIORITIES - 2,
                                   ble_stack, &ble_tcb));
#else
    configASSERT(xTaskCreate(ble_init_task, "muse_ble", 1024, NULL, configMAX_PRIORITIES - 2,
                             NULL) == pdPASS);
#endif
}
