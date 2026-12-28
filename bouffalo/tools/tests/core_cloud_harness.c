/* Exercise production credential storage/revocation code without network or RTOS. */
#include <assert.h>
#include <string.h>
#include "../../port/muse_cloud.c"
static int gate=1,deletion_failure,deleted,stored,stop_count,setup_cleared,pairing_reset;
static int revoke_during_store, autoconnect_disabled, wifi_disconnected;
static int clock_ready,sync_attempts;
volatile bool muse_wifi_ready,muse_noise_active;
bool muse_clock_ready(void){return clock_ready!=0;}
void muse_clock_sync_start(void){sync_attempts++;}
int xSemaphoreTake(SemaphoreHandle_t h,unsigned t)
{(void)h;(void)t;if(!gate)return 0;gate=0;return 1;}
int xSemaphoreGive(SemaphoreHandle_t h){(void)h;gate=1;return 1;}
int lfs_kv_set_blob(const char *key,const void *data,size_t n)
{assert(!strcmp(key,CREDS_KEY));assert(data && n<sizeof(saved));
 credentials_t restored={0};
 assert(decode_credentials(&restored,data,n));
 assert(!strcmp(restored.preferred_vm_id,"preferred"));
 assert(!decode_credentials(&restored,data,n-1));
 assert(!decode_credentials(&restored,data,n-sizeof("preferred")));
 uint8_t old[sizeof(saved)];
 memcpy(old,data,n);
 uint32_t magic=CREDS_PACKED_MAGIC;
 memcpy(old,&magic,sizeof(magic));
 assert(decode_credentials(&restored,old,n-sizeof("preferred")));
 assert(!restored.preferred_vm_id[0]);
 assert(!decode_credentials(&restored,old,n));
 stored++;
 if(revoke_during_store)muse_cloud_revoke();
 return LFS_KV_OK;}
int lfs_kv_del(const char *key)
{assert(!strcmp(key,CREDS_KEY));deleted++;return deletion_failure?-1:LFS_KV_OK;}
void muse_noise_stop(void){stop_count++;}
int wifi_mgmr_sta_autoconnect_disable(void){autoconnect_disabled++;return 0;}
int wifi_sta_disconnect(void){assert(autoconnect_disabled > wifi_disconnected);wifi_disconnected++;return 0;}
void muse_ble_setup_clear(void){setup_cleared++;}
void link_pairing_reset(void){pairing_reset++;}
bool link_pairing_commit_provisioning(uint32_t generation,bool (*commit)(void))
{assert(generation==7);return commit();}
bool link_pairing_extend_provisioning_deadline(uint32_t generation){return generation==7;}
int main(void)
{
    credentials_t credentials={.magic=CREDS_MAGIC};
    strcpy(credentials.access,"synthetic-test-access");
    credentials_t legacy={0};
    assert(decode_credentials(&legacy,(const uint8_t *)&credentials,CREDS_LEGACY_SIZE));
    assert(!strcmp(legacy.access,credentials.access));
    assert(!legacy.preferred_vm_id[0]);
    copy_preferred_vm(&credentials,"bad id");
    assert(!credentials.preferred_vm_id[0]);
    copy_preferred_vm(&credentials,"preferred");
    assert(store(&credentials,7) && stored==1 && saved.magic==CREDS_MAGIC);
    gate=0; /* Provisioning currently owns the storage gate. */
    muse_cloud_revoke();
    assert(revoked() && stop_count==1 && !valid_session(0) && !valid_session(7));
    assert(!store(&credentials,0) && stored==1);
    assert(!clear_revoked_credentials() && !deleted && saved.magic==CREDS_MAGIC);
    muse_wifi_ready=true;
    gate=1;deletion_failure=1;
    assert(!clear_revoked_credentials() && revoked() && saved.magic==CREDS_MAGIC);
    assert(muse_wifi_ready && !wifi_disconnected && !setup_cleared);
    deletion_failure=0;
    assert(clear_revoked_credentials() && !revoked() && !saved.magic);
    assert(!saved.access[0] && setup_cleared==1 && pairing_reset==1);
    assert(!muse_wifi_ready && autoconnect_disabled==1 && wifi_disconnected==1);
    /* A revocation arriving inside flash commit must not report success. */
    revoke_during_store=1;
    assert(!store(&credentials,0) && revoked());
    assert(clear_revoked_credentials() && !saved.magic && !revoked());
    assert(valid_session(0) && valid_session(7) && !valid_session(8));
    revoke_during_store=0;
    assert(store(&credentials,0));
    assert(!reconnect_ready() && !sync_attempts); /* No Wi-Fi. */
    muse_wifi_ready=true;
    assert(!reconnect_ready() && sync_attempts==1);
    assert(!reconnect_ready() && sync_attempts==2); /* Next periodic retry. */
    clock_ready=1;
    assert(reconnect_ready());
    muse_noise_active=true;
    assert(!reconnect_ready());
    muse_noise_active=false;muse_cloud_revoke();
    assert(!reconnect_ready() && sync_attempts==2);
    assert(clear_revoked_credentials());
    assert(!reconnect_ready());
    return 0;
}
