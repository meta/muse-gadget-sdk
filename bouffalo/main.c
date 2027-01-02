#include "muse_target.h"
#include "muse_media.h"
#include "board.h"
#include "shell.h"
#include "muse_platform.h"
#include "private_config.h"
#include "task.h"
#include "lwip/netif.h"
#include "wifi_mgmr_ext.h"
#include "wifi_mgmr.h"
#include "async_event.h"
#include "link_pairing.h"
#include "muse_cloud.h"
#include "muse_pairing_button.h"
#include "muse_home_link.h"
#include "mm.h"
#include <string.h>
#include <stdlib.h>

#if defined(MUSE_HOME_LINK_PRODUCT) && !defined(CONFIG_MUSE_HOME_LINK)
#error "Home Link product identity requires CONFIG_MUSE_HOME_LINK"
#endif

#ifdef MUSE_HOME_LINK_PRODUCT
#define MUSE_NODE_ID_PREFIX "homelink"
#else
#define MUSE_NODE_ID_PREFIX "gadget"
#endif

volatile bool muse_wifi_ready;
volatile bool muse_wifi_manager_ready;
char muse_device_name[32] = "MuseGadget-" MUSE_CHIP_NAME;
char muse_mac[18] = "";
char muse_node_id[48] = "";
char muse_device_id[48] = "";
extern void shell_init_with_task(struct bflb_device_s *);
void __attribute__((noinline)) vAssertCalled(void)
{
    printf("MUSE ASSERT_CALLER %p\r\n", __builtin_return_address(0));
    __asm__ volatile("ebreak");
    for (;;) {
    }
}

void __attribute__((noinline)) vApplicationMallocFailedHook(void)
{
    printf("MUSE MALLOC_FAILED task=%s caller=%p internal_free=%u\r\n", pcTaskGetName(NULL),
           __builtin_return_address(0), (unsigned)kfree_size(MM_HEAP_OCRAM_0));
    __asm__ volatile("ebreak");
    for (;;) {
    }
}

int muse_wifi_connect(const char *ssid, const char *password)
{
    if (!muse_wifi_manager_ready || !ssid || !*ssid || strlen(ssid) > 32 || !password ||
        strlen(password) > 63)
        return -1;
    wifi_mgmr_sta_connect_params_t params = {0};
    memcpy(params.ssid, ssid, strlen(ssid));
    params.ssid_len = strlen(ssid);
    memcpy(params.key, password, strlen(password));
    params.key_len = strlen(password);
    muse_wifi_ready = false;
    params.use_dhcp = 1;
    params.pmf_cfg = 1;
    params.wpa_flags = WIFI_MGMR_STA_PREFER_WPA2;
    return wifi_mgmr_sta_connect(&params);
}
static void wifi_events(async_input_event_t ev, void *priv)
{
    (void)priv;
    switch (ev->code) {
    case CODE_WIFI_ON_SCAN_DONE:
        muse_ble_wifi_scan_done();
        break;
    case CODE_WIFI_ON_GOT_IP:
        muse_wifi_ready = true;
        printf("MUSE WIFI_GOT_IP %s heap=%u\r\n", ip4addr_ntoa(netif_ip4_addr(netif_default)),
               (unsigned)kfree_size(0));
        muse_clock_sync_start();
        break;
    case CODE_WIFI_ON_DISCONNECT:
        muse_wifi_ready = false;
        printf("MUSE WIFI_DISCONNECTED\r\n");
        break;
    default:
        break;
    }
}
static void init_task(void *arg)
{
    (void)arg;
    /* SYSINIT has completed board, storage, RF and TCP/IP before main(). */
    shell_init_with_task(bflb_device_get_by_name("uart0"));
    uint8_t mac[6];
    wifi_mgmr_sta_mac_get(mac);
    snprintf(muse_mac, sizeof(muse_mac), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2],
             mac[3], mac[4], mac[5]);
    snprintf(muse_device_name, sizeof(muse_device_name), "MuseGadget%02X%02X%02X", mac[3], mac[4],
             mac[5]);
    snprintf(muse_node_id, sizeof(muse_node_id), MUSE_NODE_ID_PREFIX "-%02x%02x%02x", mac[3],
             mac[4], mac[5]);
    snprintf(muse_device_id, sizeof(muse_device_id), "hatch-link:%s", muse_mac);
    link_pairing_init(muse_node_id, muse_device_id, muse_mac, MUSE_FIRMWARE_VERSION,
                      MUSE_SDK_TOKEN);
    printf("MUSE " MUSE_CHIP_NAME " starting; SDK token=%s\r\n",
           *MUSE_SDK_TOKEN ? "configured" : "missing");
    printf("MUSE SELFTEST %s\r\n", muse_noise_selftest() == 0 ? "PASS" : "FAIL");
    muse_media_init();
    muse_pairing_button_init();
    muse_cloud_init();
    muse_wifi_manager_ready = true;
    wifi_mgmr_sta_autoconnect_enable();
    printf("MUSE WIFI_MANAGER_READY\r\n");
    char ssid[33], password[64];
    if (muse_cloud_saved_wifi(ssid, password))
        muse_wifi_connect(ssid, password);
    else if (*MUSE_WIFI_SSID)
        muse_wifi_connect(MUSE_WIFI_SSID, MUSE_WIFI_PASSWORD);
    muse_ble_start();
    vTaskDelete(NULL);
}
static int status_cli(int argc, char **argv)
{
    printf("MUSE STATUS name=%s wifi=%d token=%s heap=%u pairing=%d cloud=%d clock=%d ocram=%u "
           "psram=%u\r\n",
           muse_device_name, muse_wifi_ready, *MUSE_SDK_TOKEN ? "configured" : "missing",
           (unsigned)kfree_size(0), link_pairing_session_confirmed(), muse_noise_connected,
           muse_clock_ready(), (unsigned)kfree_size(MM_HEAP_OCRAM_0),
           (unsigned)kfree_size(MM_HEAP_PSRAM_0));
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(status_cli, muse_status, Muse device status);
#ifdef CONFIG_MUSE_HOME_LINK
static int home_link_cli(int argc, char **argv)
{
    if (argc != 1)
        return -1;
    cJSON *r = muse_home_link_status();
    char *text = r ? cJSON_PrintUnformatted(r) : NULL;
    if (text) {
        printf("MUSE HOME_LINK %s ocram=%u psram=%u\r\n", text,
               (unsigned)kfree_size(MM_HEAP_OCRAM_0), (unsigned)kfree_size(MM_HEAP_PSRAM_0));
        free(text);
    }
    cJSON_Delete(r);
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(home_link_cli, muse_homelink, Report Home Link status);
static void *json_alloc_psram(size_t n)
{
    return kmalloc(n, MM_FLAG_HEAP_PSRAM_0);
}
#endif
static int pair_button_cli(int argc, char **argv)
{
    cJSON *r = muse_pairing_button_status();
    char *text = r ? cJSON_PrintUnformatted(r) : NULL;
    if (text) {
        printf("MUSE PAIRING_BUTTON_STATUS %s\r\n", text);
        free(text);
    }
    cJSON_Delete(r);
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(pair_button_cli, muse_pair_button, Read BOOT pairing confirmation status);
static int unpair_cli(int argc, char **argv)
{
    return muse_cloud_unpair();
}
SHELL_CMD_EXPORT_ALIAS(unpair_cli, muse_unpair, Remove saved Muse pairing and Wi-Fi credentials);

int main(void)
{
#ifdef CONFIG_MUSE_HOME_LINK
    /* JSON trees are task-only data; keep internal RAM for Wi-Fi and DMA. */
    cJSON_Hooks hooks = {json_alloc_psram, free};
    cJSON_InitHooks(&hooks);
#endif
    muse_clock_init();
    async_register_event_filter(EV_WIFI, wifi_events, NULL);
    configASSERT(xTaskCreate(init_task, "muse_init", 4096, NULL, 10, NULL) == pdPASS);
    return 0;
}
