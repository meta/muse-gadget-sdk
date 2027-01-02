/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define pdMS_TO_TICKS(x) (x)
#define CREDS_MAGIC 0x4d555331U
#define CREDS_PENDING_MAGIC 0x4d555330U
#define mbedtls_platform_zeroize(p,n) memset((p),0,(n))
#define xSemaphoreGive(lock) ((void)(lock))
typedef struct {uint32_t magic;char ssid[33],password[64];} credentials_t;
typedef struct {credentials_t creds;uint32_t generation;bool network_only;} provision_t;
static int operation_lock;
static credentials_t saved;
/* Simulated station: two reachable networks, joined asynchronously. */
static bool muse_wifi_ready,autoconnect,connecting,correct,wrong_ssid,stuck_disconnect,start_error;
static unsigned now_ms,cancel_at,disconnect_done,connect_done,disconnects,connects;
static int state;
static char current_ssid[33],target_ssid[33];
/* Provisioning collaborators. */
static const char *cloud_result;
static bool store_ok,revoke,revoke_in_cloud,expire_after_join;
static unsigned ready_checks,stores,noise_stops,setups;
static bool revoked(void){return revoke;}
static bool valid_session(uint32_t generation)
{
    if(revoke)return false;
    /* The first check after joining the candidate passes; the next one fails. */
    if(expire_after_join && muse_wifi_ready && !strcmp(current_ssid,"test-network") && ++ready_checks>1)return false;
    return !generation || now_ms<cancel_at;
}
static void wifi_mgmr_sta_autoconnect_disable(void){autoconnect=false;}
static void wifi_mgmr_sta_autoconnect_enable(void){autoconnect=true;}
static void wifi_sta_disconnect(void){disconnects++;connecting=false;state=2;disconnect_done=now_ms+100;}
static int wifi_mgmr_sta_state_get(void){return state==2;}
static int muse_wifi_connect(const char*ssid,const char*password)
{
    assert(!autoconnect && !muse_wifi_ready && state==0);
    connects++;if(start_error)return -1;
    strcpy(target_ssid,ssid);
    correct=(!strcmp(ssid,"test-network") && !strcmp(password,"correct-key")) ||
            (!strcmp(ssid,"home-network") && !strcmp(password,"home-key"));
    connecting=true;connect_done=now_ms+500;state=1;return 0;
}
static void wifi_mgmr_sta_ssid_get(char *out){strcpy(out,wrong_ssid?"old-network":current_ssid);}
static void vTaskDelay(unsigned ms)
{
    now_ms+=ms;assert(now_ms<40000);
    if(connecting){if(correct && now_ms>=connect_done){muse_wifi_ready=true;state=2;strcpy(current_ssid,target_ssid);}}
    else if(!stuck_disconnect && now_ms>=disconnect_done){state=0;muse_wifi_ready=false;current_ssid[0]=0;}
}
static void muse_noise_stop(void){noise_stops++;}
static void muse_ble_pairing_status(const char *status,uint32_t generation){(void)status;(void)generation;}
static void muse_ble_setup_complete(void){setups++;}
static bool muse_clock_ready(void){return true;}
static const char *connect_cloud(credentials_t *creds,uint32_t generation)
{
    (void)creds;(void)generation;
    if(revoke_in_cloud)revoke=true;
    return cloud_result;
}
static bool store(credentials_t *creds,uint32_t generation)
{
    (void)generation;stores++;
    if(store_ok)memcpy(&saved,creds,sizeof(saved));
    return store_ok;
}
#include "wifi_verify_impl.h" /* extracted from port/muse_cloud.c */
static void reset(void)
{
    muse_wifi_ready=true;autoconnect=true;connecting=correct=wrong_ssid=stuck_disconnect=start_error=false;
    now_ms=disconnects=connects=0;cancel_at=UINT32_MAX;state=2;strcpy(current_ssid,"home-network");
    saved=(credentials_t){CREDS_MAGIC,"home-network","home-key"};
    cloud_result=NULL;store_ok=true;revoke=revoke_in_cloud=expire_after_join=false;ready_checks=stores=noise_stops=setups=0;
}
static void provision(const char *ssid,const char *password,bool network_only)
{
    provision_t *job=calloc(1,sizeof(*job));assert(job);
    job->creds.magic=network_only?CREDS_MAGIC:CREDS_PENDING_MAGIC;
    strcpy(job->creds.ssid,ssid);strcpy(job->creds.password,password);
    job->generation=network_only?0:1;job->network_only=network_only;
    provision_run(job);
    vTaskDelay(1000); /* let a restore join finish */
}
static bool on_saved_network(void){return muse_wifi_ready && autoconnect && !strcmp(current_ssid,"home-network");}
static void verify_cases(void)
{
    credentials_t c={0,"test-network","correct-key"};const char*error;
    reset();assert(!connect_wifi_verified(&c,1));assert(connects==1 && disconnects==1 && muse_wifi_ready && autoconnect);
    reset();strcpy(c.password,"wrong-key");error=connect_wifi_verified(&c,1);
    assert(error && !strcmp(error,"wifi_failed") && connects==1 && !muse_wifi_ready && !autoconnect);
    strcpy(c.password,"correct-key");
    reset();wrong_ssid=true;error=connect_wifi_verified(&c,1);assert(error && !strcmp(error,"wifi_failed") && !autoconnect);
    reset();cancel_at=0;assert(connect_wifi_verified(&c,1) && !connects && !disconnects);
    reset();cancel_at=200;error=connect_wifi_verified(&c,1);assert(error && !strcmp(error,"error_pairing_unavailable") && !autoconnect);
    reset();stuck_disconnect=true;assert(connect_wifi_verified(&c,1) && !connects && now_ms==5000);
    reset();start_error=true;assert(connect_wifi_verified(&c,1) && connects==1 && !autoconnect);
    reset();cancel_at=0;assert(!connect_wifi_verified(&c,0)); /* Local recovery has no BLE session. */
    puts("Wi-Fi credential verification PASS: same-SSID wrong key rejected; verified rejoin, SSID check, expiry, disconnect timeout, SDK error, local recovery (8 cases)");
}
static void rollback_cases(void)
{
    /* The candidate network joins and gets an IP, then a later step fails. */
    reset();cloud_result="auth_failed";provision("test-network","correct-key",false);
    assert(connects==2 && on_saved_network() && !strcmp(saved.ssid,"home-network") && !setups);
    reset();store_ok=false;provision("test-network","correct-key",false);
    assert(stores==1 && noise_stops==1 && connects==2 && on_saved_network());
    reset();expire_after_join=true;provision("test-network","correct-key",false);
    assert(connects==2 && on_saved_network() && !stores);
    reset();store_ok=false;provision("test-network","correct-key",true); /* local Wi-Fi update */
    assert(connects==2 && on_saved_network());
    /* A wrong key never reaches the candidate network; the saved one is rejoined. */
    reset();provision("test-network","wrong-key",false);
    assert(connects==2 && on_saved_network() && !stores);
    /* Retrying the saved network itself needs no second join. */
    reset();cloud_result="auth_failed";provision("home-network","home-key",false);
    assert(connects==1 && on_saved_network());
    /* Nothing to restore without a saved setup or while unpairing. */
    reset();saved.magic=0;cloud_result="auth_failed";provision("test-network","correct-key",false);
    assert(connects==1 && !strcmp(current_ssid,"test-network"));
    reset();cloud_result="error_pairing_unavailable";revoke_in_cloud=true;provision("test-network","correct-key",false);
    assert(connects==1 && !strcmp(current_ssid,"test-network"));
    /* Success keeps the new network and its saved record. */
    reset();provision("test-network","correct-key",false);
    assert(connects==1 && setups==1 && !strcmp(current_ssid,"test-network") && !strcmp(saved.ssid,"test-network") && saved.magic==CREDS_MAGIC);
    puts("Provisioning rollback PASS: saved network restored after cloud, storage and session failures following a successful join (9 cases)");
}
int main(int argc,char **argv)
{
    if(argc>1 && !strcmp(argv[1],"rollback"))rollback_cases();
    else verify_cases();
    return 0;
}
