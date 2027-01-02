#include "muse_cloud.h"
#include "muse_platform.h"
#include "link_pairing.h"
#include "muse_server_hosts.h"
#include "private_config.h"
#include "task.h"
#include "lfs_kv.h"
#include "wifi_mgmr_ext.h"
#include "mbedtls/platform_util.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#if defined(BL616CL)
#include "mm.h"
#endif

/* One versioned record makes token rotation and setup completion atomic. */
/* Keep credentials scoped to the identity that was offered during pairing. */
#ifdef MUSE_HOME_LINK_PRODUCT
#define CREDS_KEY "muse_creds_v1"
#else
#define CREDS_KEY "muse_gadget_v1"
#endif
#define CREDS_MAGIC 0x4d555331U
#define CREDS_PENDING_MAGIC 0x4d555330U
#define CREDS_PACKED_MAGIC 0x4d555332U
#define CREDS_PACKED_PENDING_MAGIC 0x4d555333U
#define CREDS_PACKED_VM_MAGIC 0x4d555334U
typedef struct {
    uint32_t magic;
    char ssid[33],password[64],access[2048],refresh[2048];
    char api[256],noise[256];
    char preferred_vm_id[65];
} credentials_t;
/* The original fixed-width record ended with noise plus uint32_t padding. */
#define CREDS_LEGACY_SIZE     ((offsetof(credentials_t, preferred_vm_id) + sizeof(uint32_t) - 1) & ~(sizeof(uint32_t) - 1))
typedef struct { credentials_t creds; uint32_t generation; bool network_only; } provision_t;
static SemaphoreHandle_t operation_lock;
static credentials_t saved __attribute__((section(".psram_noinit"),aligned(64)));
static credentials_t *commit_record;
static bool sdk_report_attempted;
static bool revoke_pending;
static bool revoked(void) { return __atomic_load_n(&revoke_pending,__ATOMIC_ACQUIRE); }
void muse_cloud_revoke(void)
{
    __atomic_store_n(&revoke_pending,true,__ATOMIC_RELEASE);
    muse_noise_stop();
    printf("MUSE UNPAIR_REQUESTED\r\n");
}
static TaskHandle_t provision_worker;
static provision_t *pending_provision;
static StaticTask_t provision_tcb,reconnect_tcb;
/* SDK heap_3 allocates dynamic task stacks only from OCRAM. Keep these
 * large, permanent TLS-worker stacks in PSRAM, as the SDK WebRTC example does. */
static StackType_t provision_stack[8192] __attribute__((section(".psram_noinit"),aligned(16)));
static StackType_t reconnect_stack[8192] __attribute__((section(".psram_noinit"),aligned(16)));

/* BL616CL's internal heap is nearly exhausted once Wi-Fi and BLE run; keep the
 * provisioning and reconnect records in PSRAM there. */
static void *credential_work_alloc(size_t bytes)
{
#if defined(BL616CL)
    void *p=kmalloc(bytes,MM_FLAG_HEAP_PSRAM_0);
    if(p)memset(p,0,bytes);
    return p;
#else
    return calloc(1,bytes);
#endif
}
static bool text_copy(char *out,size_t cap,const char *value,bool required)
{
    if(!value || strlen(value)>=cap || strpbrk(value,"\r\n") || (required && !*value))return false;
    strcpy(out,value);return true;
}
static const char *field(cJSON *root,const char *name)
{
    cJSON *item=cJSON_GetObjectItemCaseSensitive(root,name);
    return cJSON_IsString(item)?item->valuestring:NULL;
}
static void secure_free(char *value)
{
    if(value){mbedtls_platform_zeroize(value,strlen(value));free(value);}
}
static void wipe_json(cJSON *json)
{
    for(cJSON *item=json;item;item=item->next){
        if(item->valuestring)mbedtls_platform_zeroize(item->valuestring,strlen(item->valuestring));
        if(item->child)wipe_json(item->child);
    }
}
static void delete_json(cJSON *json) {wipe_json(json);cJSON_Delete(json);}
static bool valid_session(uint32_t generation)
{
    return !revoked() && (!generation || link_pairing_extend_provisioning_deadline(generation));
}
/* Keep the key and read the legacy fixed-width record for upgrades. Each
 * packed field includes its terminator so unused token capacity stays in RAM. */
static bool decode_credentials(credentials_t *out,const uint8_t *data,size_t size)
{
    if(size<sizeof(out->magic))return false;
    uint32_t magic;
    memcpy(&magic,data,sizeof(magic));
    if(magic==CREDS_MAGIC || magic==CREDS_PENDING_MAGIC){
        if(size!=CREDS_LEGACY_SIZE)return false;
        memcpy(out,data,offsetof(credentials_t,preferred_vm_id));
        out->preferred_vm_id[0]=0;
        return memchr(out->ssid,0,sizeof(out->ssid)) &&
               memchr(out->password,0,sizeof(out->password)) &&
               memchr(out->access,0,sizeof(out->access)) &&
               memchr(out->refresh,0,sizeof(out->refresh)) &&
               memchr(out->api,0,sizeof(out->api)) &&
               memchr(out->noise,0,sizeof(out->noise));
    }
    if(magic!=CREDS_PACKED_MAGIC && magic!=CREDS_PACKED_PENDING_MAGIC &&
       magic!=CREDS_PACKED_VM_MAGIC)return false;

    char *fields[]={out->ssid,out->password,out->access,out->refresh,out->api,out->noise};
    const size_t caps[]={sizeof(out->ssid),sizeof(out->password),sizeof(out->access),
                         sizeof(out->refresh),sizeof(out->api),sizeof(out->noise)};
    size_t offset=sizeof(magic);
    for(size_t i=0;i<sizeof(fields)/sizeof(fields[0]);i++){
        const uint8_t *end=memchr(data+offset,0,size-offset);
        if(!end)return false;
        size_t length=(size_t)(end-(data+offset))+1;
        if(length>caps[i])return false;
        memcpy(fields[i],data+offset,length);
        offset+=length;
    }
    out->preferred_vm_id[0]=0;
    if(magic==CREDS_PACKED_VM_MAGIC){
        size_t remaining=size-offset;
        const uint8_t *end=memchr(data+offset,0,remaining);
        if(!remaining || remaining>sizeof(out->preferred_vm_id) || end!=data+size-1)return false;
        memcpy(out->preferred_vm_id,data+offset,remaining);
    } else if(offset!=size)return false;
    out->magic=magic==CREDS_PACKED_PENDING_MAGIC?CREDS_PENDING_MAGIC:CREDS_MAGIC;
    return true;
}
static bool commit_saved(void)
{
    if(revoked() || !commit_record)return false;
    const credentials_t *record=commit_record;
    const char *fields[]={record->ssid,record->password,record->access,record->refresh,
                          record->api,record->noise,record->preferred_vm_id};
    size_t lengths[sizeof(fields)/sizeof(fields[0])];
    uint32_t magic=record->magic==CREDS_MAGIC?CREDS_PACKED_MAGIC:CREDS_PACKED_PENDING_MAGIC;
    size_t size=sizeof(magic);
    size_t count=sizeof(fields)/sizeof(fields[0]);
    if (*record->preferred_vm_id) {
        magic = CREDS_PACKED_VM_MAGIC;
    } else {
        count--;
    }
    for(size_t i=0;i<count;i++){
        lengths[i]=strlen(fields[i])+1;
        size+=lengths[i];
    }

    uint8_t *data=credential_work_alloc(size);
    if(!data)return false;
    memcpy(data,&magic,sizeof(magic));
    size_t offset=sizeof(magic);
    for(size_t i=0;i<count;i++){
        memcpy(data+offset,fields[i],lengths[i]);
        offset+=lengths[i];
    }
    bool ok=lfs_kv_set_blob(CREDS_KEY,data,size)==LFS_KV_OK;
    mbedtls_platform_zeroize(data,size);
    free(data);
    if(ok)memcpy(&saved,record,sizeof(saved));
    return ok;
}
static bool store(credentials_t *creds,uint32_t generation)
{
    commit_record=creds;
    bool ok=generation?link_pairing_commit_provisioning(generation,commit_saved):commit_saved();
    commit_record=NULL;return ok && !revoked();
}
enum {
    API_FAILED = -1,
    API_FORBIDDEN = -2,
    API_UNAUTHORIZED = -3,
};

static int api_request(credentials_t *creds,const char *path,const char *method,const char *auth,const char *body,cJSON **json)
{
    char url[384];int n=snprintf(url,sizeof(url),"%s%s",creds->api,path);
    *json=NULL;if(n<0 || (size_t)n>=sizeof(url))return -1;
    char *response=NULL;int status=0;
    int rc=muse_https_json(url,method,auth,body,&response,&status);
    if(!rc && status>=200 && status<300)*json=muse_json_parse(response);
    secure_free(response);
    if(rc)return -1;
    if(status==401)return API_UNAUTHORIZED;
    if(status==403)return API_FORBIDDEN;
    return cJSON_IsObject(*json)?0:-1;
}
static int rotate_tokens(credentials_t *creds)
{
    cJSON *body=cJSON_CreateObject(),*reply=NULL;if(!body)return API_FAILED;
    cJSON_AddStringToObject(body,"device_id",muse_node_id);
    cJSON_AddStringToObject(body,"sdk_token",MUSE_SDK_TOKEN);
    char *text=cJSON_PrintUnformatted(body);delete_json(body);if(!text)return API_FAILED;
    const char *raw=strrchr(creds->refresh,':');raw=raw?raw+1:creds->refresh;
    char auth[2080];int n=snprintf(auth,sizeof(auth),"hatch_refresh:%s",raw);
    int rc=n>0 && (size_t)n<sizeof(auth)?api_request(creds,"/device_token/refresh","POST",auth,text,&reply):-1;
    secure_free(text);mbedtls_platform_zeroize(auth,sizeof(auth));
    const char *access=field(reply,"access_token"),*refresh=field(reply,"refresh_token");
    bool ok=!rc && access && refresh && *access && *refresh && strlen(access)<sizeof(creds->access) && strlen(refresh)<sizeof(creds->refresh) && !strpbrk(access,"\r\n") && !strpbrk(refresh,"\r\n");
    if(ok){mbedtls_platform_zeroize(creds->access,sizeof(creds->access));mbedtls_platform_zeroize(creds->refresh,sizeof(creds->refresh));strcpy(creds->access,access);strcpy(creds->refresh,refresh);printf("MUSE TOKENS_REFRESHED\r\n");}
    delete_json(reply);return ok ? 0 : (rc ? rc : API_FAILED);
}
static bool vm_id(cJSON *entry,char id[129])
{
    const char *value=field(entry,"vm_id");
    if(value && *value)return text_copy(id,129,value,true);
    const char *url=field(entry,"vm_ws_url");if(!url)url=field(entry,"vm_url");
    const char *host=url?strstr(url,"://"):NULL;if(!host)return false;host+=3;
    /* Same hostname fallback as the official SDK: VM-ID.metaaivm.com. */
    const char *end=strpbrk(host,".:/");size_t len=end?(size_t)(end-host):strlen(host);
    if(!len || len>128)return false;
    memcpy(id,host,len);id[len]=0;return true;
}
static bool endpoints_allowed(credentials_t *creds)
{
    size_t length = strlen(creds->api);
    while (length > 8 && creds->api[length - 1] == '/')
        creds->api[--length] = 0;
    return *creds->api && *creds->noise && muse_server_api_allowed(creds->api) &&
           muse_server_noise_allowed(creds->noise);
}

static void copy_preferred_vm(credentials_t *creds, const char *value)
{
    if (!value || strlen(value) >= sizeof(creds->preferred_vm_id))
        return;
    for (const unsigned char *p = (const unsigned char *)value; *p; p++)
        if (*p < 0x21 || *p > 0x7e)
            return;
    strcpy(creds->preferred_vm_id, value);
}

static const char *connect_cloud(credentials_t *creds,uint32_t generation)
{
    if(!valid_session(generation))return "error_pairing_unavailable";
    if(!muse_clock_ready())return "error_time_sync";
    if(!endpoints_allowed(creds))return "error_server_host";
    /* Official SDKs report the SDK token once per boot, even while the App's
     * access token is valid. Reporting failure alone never revokes pairing. */
    if(*MUSE_SDK_TOKEN && !sdk_report_attempted){
        sdk_report_attempted=true;printf("MUSE SDK_REPORT_ATTEMPT\r\n");
        if(!rotate_tokens(creds)){
            if(!generation && !store(creds,0))return "error_storage";
            printf("MUSE SDK_REPORT_OK\r\n");
        }else printf("MUSE SDK_REPORT_FAILED_KEEPING_CREDENTIALS\r\n");
    }
    cJSON *reply=NULL;int rc=api_request(creds,"/fetch_vms","GET",creds->access,NULL,&reply);
    if (rc == API_UNAUTHORIZED || rc == API_FORBIDDEN) {
        delete_json(reply);
        reply = NULL;
        int refresh = rotate_tokens(creds);
        if (refresh) {
            /* A refused trial belongs to provisioning, which restores the previous setup. */
            if (refresh == API_UNAUTHORIZED && !generation)
                muse_cloud_revoke();
            return "auth_failed";
        }
        if (!generation && !store(creds, 0))
            return "error_storage";
        rc = api_request(creds, "/fetch_vms", "GET", creds->access, NULL, &reply);
    }
    if(rc){delete_json(reply);return "auth_failed";}
    cJSON *list=cJSON_GetObjectItemCaseSensitive(reply,"vm_list"),*entry,*target=NULL;
    char id[129];
    if (cJSON_IsArray(list)) {
        cJSON_ArrayForEach(entry, list) {
            const char *token = field(entry, "vm_auth_token");
            if (!token || !*token || strlen(token) >= 2048 || strpbrk(token, "\r\n") ||
                !vm_id(entry, id))
                continue;
            if (!strcmp(id, creds->preferred_vm_id)) {
                target = entry;
                break;
            }
            if (!target || (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(target, "default")) &&
                            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(entry, "default"))))
                target = entry;
        }
    }
    if(!target){printf("MUSE VM_LIST_NO_USABLE_ENTRY\r\n");delete_json(reply);return "auth_failed";}
    vm_id(target,id);printf("MUSE VM_CREDENTIALS_READY entries=%d selected_default=%d\r\n",cJSON_GetArraySize(list),cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(target,"default")));
    if(!valid_session(generation)){delete_json(reply);return "error_pairing_unavailable";}
    rc=muse_noise_start(creds->noise,443,id,field(target,"vm_auth_token"),1);
    delete_json(reply);if(rc)return "auth_failed";
    for(unsigned i=0;i<180;i++){
        vTaskDelay(pdMS_TO_TICKS(250));
        if(!valid_session(generation)){muse_noise_stop();return "error_pairing_unavailable";}
        if(muse_noise_connected)return NULL;
        if(!muse_noise_active && i>1)return "auth_failed";
    }
    muse_noise_stop();return "auth_failed";
}
static const char *connect_wifi_verified(const credentials_t *creds,uint32_t generation)
{
    /* An existing connection to this SSID does not validate the submitted
     * password. Rejoin with the candidate credentials before persisting them. */
    const char *error="wifi_failed";
    const char *stage="disconnect";
    if(!valid_session(generation))return "error_pairing_unavailable";
    wifi_mgmr_sta_autoconnect_disable();
    wifi_sta_disconnect();
    for(unsigned i=0;i<100 && wifi_mgmr_sta_state_get();i++){
        if(!valid_session(generation)){error="error_pairing_unavailable";goto failed;}
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if(wifi_mgmr_sta_state_get())goto failed;
    muse_wifi_ready=false;
    stage="start";
    printf("MUSE WIFI_REJOIN_START\r\n");
    if(muse_wifi_connect(creds->ssid,creds->password))goto failed;
    stage="dhcp";
    for(unsigned i=0;i<120;i++){
        if(!valid_session(generation)){error="error_pairing_unavailable";goto failed;}
        if(muse_wifi_ready){
            char current[33]={0};
            wifi_mgmr_sta_ssid_get(current);
            if(strcmp(current,creds->ssid)){stage="ssid";goto failed;}
            wifi_mgmr_sta_autoconnect_enable();
            printf("MUSE WIFI_CREDENTIALS_VERIFIED\r\n");
            return NULL;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
failed:
    printf("MUSE WIFI_VERIFY_FAILED stage=%s connected=%d\r\n",stage,wifi_mgmr_sta_state_get());
    muse_wifi_ready=false;
    wifi_sta_disconnect();
    return error;
}
/* A failed attempt can leave the station on the candidate network with an IP
 * address; rejoin the saved network unless the candidate is that network. */
static void restore_saved_wifi(const credentials_t *attempted)
{
    if(!saved.magic || revoked())return;
    if(muse_wifi_ready && !strcmp(attempted->ssid,saved.ssid) && !strcmp(attempted->password,saved.password))return;
    wifi_mgmr_sta_autoconnect_disable();
    wifi_sta_disconnect();
    for(unsigned i=0;i<100 && wifi_mgmr_sta_state_get();i++)vTaskDelay(pdMS_TO_TICKS(50));
    printf("MUSE WIFI_RESTORE_SAVED\r\n");
    if(muse_wifi_connect(saved.ssid,saved.password))printf("MUSE WIFI_RESTORE_FAILED\r\n");
    wifi_mgmr_sta_autoconnect_enable();
}
static void provision_run(provision_t *job)
{
    uint32_t generation=job->generation;const char *error=NULL;
    const credentials_t *attempted=NULL;bool committed=false;
    if(!valid_session(generation))goto done;
    if(job->network_only){
        muse_noise_stop();
        attempted=&job->creds;
        error=connect_wifi_verified(&job->creds,0);
        if(!error && !store(&job->creds,0))error="error_storage";
        if(!error){committed=true;printf("MUSE WIFI_UPDATE_SAVED account_credentials_preserved=1\r\n");}
        goto done;
    }
    muse_ble_pairing_status("wifi_connecting",generation);
    attempted=&job->creds;
    error=connect_wifi_verified(&job->creds,generation);
    if(error)goto done;
    if(!valid_session(generation))goto done;
    muse_ble_pairing_status("wifi_connected",generation);
    for(unsigned i=0;i<80 && !muse_clock_ready();i++)vTaskDelay(pdMS_TO_TICKS(250));
    error=connect_cloud(&job->creds,generation);
    if(error)goto done;
    job->creds.magic=CREDS_MAGIC;
    if(!store(&job->creds,generation)){muse_noise_stop();error="error_storage";goto done;}
    committed=true;
    if(revoked())goto done;
    muse_ble_setup_complete();
    muse_ble_pairing_status("auth_ok",generation);
done:
    if(error){
        if(job->network_only)printf("MUSE WIFI_UPDATE_FAILED %s\r\n",error);
        else {printf("MUSE PROVISION_FAILED %s\r\n",error);muse_ble_pairing_status(error,generation);}
    }
    /* Failed candidate credentials must not replace an existing setup. */
    if(attempted && !committed)restore_saved_wifi(attempted);
    mbedtls_platform_zeroize(job,sizeof(*job));free(job);xSemaphoreGive(operation_lock);
}
static void provision_task(void *unused)
{
    (void)unused;
    for(;;){ulTaskNotifyTake(pdTRUE,portMAX_DELAY);provision_t *job=pending_provision;pending_provision=NULL;if(job)provision_run(job);}
}
int muse_cloud_provision(cJSON *root)
{
    if(revoked())return -1;
    uint32_t generation=link_pairing_mark_provisioning_active();if(!generation)return -1;
    if(xSemaphoreTake(operation_lock,0)!=pdTRUE){muse_ble_pairing_status("error_operation_in_progress",generation);return -1;}
    provision_t *job=credential_work_alloc(sizeof(*job));
    const char *kind=field(root,"token_type"),*api=field(root,"api_url_v2"),*noise=field(root,"noise_host");
    bool ok=job && kind && !strcmp(kind,"device") && text_copy(job->creds.ssid,33,field(root,"ssid"),true) && text_copy(job->creds.password,64,field(root,"password"),false) && text_copy(job->creds.access,2048,field(root,"access_token"),true) && text_copy(job->creds.refresh,2048,field(root,"refresh_token"),true) && text_copy(job->creds.api,256,api && *api?api:"https://api.muse.ai",true) && text_copy(job->creds.noise,256,noise && *noise?noise:"hatch.metaaivm.com",true);
    const char *error = NULL;
    if (!ok)
        error = "error_missing_credentials";
    else if (!endpoints_allowed(&job->creds))
        error = "error_server_host";
    if (error) {
        if (job) {
            mbedtls_platform_zeroize(job, sizeof(*job));
            free(job);
        }
        xSemaphoreGive(operation_lock);
        muse_ble_pairing_status(error, generation);
        return -1;
    }
    copy_preferred_vm(&job->creds, field(root, "preferred_vm_id"));
    job->creds.magic=CREDS_PENDING_MAGIC;job->generation=generation;
    pending_provision=job;xTaskNotifyGive(provision_worker);
    return 0;
}
int muse_cloud_update_wifi(const char *ssid,const char *password)
{
    if(revoked() || !muse_wifi_manager_ready || xSemaphoreTake(operation_lock,0)!=pdTRUE)return -1;
    provision_t *job=saved.magic==CREDS_MAGIC?credential_work_alloc(sizeof(*job)):NULL;
    if(job)memcpy(&job->creds,&saved,sizeof(saved));
    if(!job || !text_copy(job->creds.ssid,sizeof(job->creds.ssid),ssid,true) ||
       !text_copy(job->creds.password,sizeof(job->creds.password),password,false)){
        if(job){mbedtls_platform_zeroize(job,sizeof(*job));free(job);}
        xSemaphoreGive(operation_lock);return -1;
    }
    job->network_only=true;
    pending_provision=job;xTaskNotifyGive(provision_worker);
    printf("MUSE WIFI_UPDATE_QUEUED\r\n");
    return 0;
}
/* Called only by the credential worker with no operation in progress. */
static bool clear_revoked_credentials(void)
{
    if (!revoked() || xSemaphoreTake(operation_lock, 0) != pdTRUE)
        return false;

    if (lfs_kv_del(CREDS_KEY) != LFS_KV_OK) {
        printf("MUSE UNPAIR_STORAGE_RETRY\r\n");
        xSemaphoreGive(operation_lock);
        return false;
    }

    mbedtls_platform_zeroize(&saved, sizeof(saved));
    sdk_report_attempted = false;
    muse_noise_stop();
    wifi_mgmr_sta_autoconnect_disable();
    wifi_sta_disconnect();
    muse_wifi_ready = false;
    link_pairing_reset();
    muse_ble_setup_clear();
    __atomic_store_n(&revoke_pending, false, __ATOMIC_RELEASE);
    xSemaphoreGive(operation_lock);
    printf("MUSE CREDENTIALS_CLEARED\r\n");
    return true;
}
static bool reconnect_ready(void)
{
    if(revoked() || !saved.magic || !muse_wifi_ready || muse_noise_active)return false;
    if(!muse_clock_ready()){
        /* The SNTP worker stops after a bounded batch. Retry later instead of
         * waiting forever when DNS/NTP was unavailable during boot. */
        muse_clock_sync_start();return false;
    }
    return true;
}
static void reconnect_task(void *unused)
{
    (void)unused;
    unsigned retry_ticks=0;
    for(;;){
        vTaskDelay(pdMS_TO_TICKS(1000));
        if(revoked()){
            /* Storage failures keep pairing/reconnect blocked until deletion succeeds. */
            clear_revoked_credentials();retry_ticks=0;continue;
        }
        if(++retry_ticks<30)continue;
        retry_ticks=0;
        if(!reconnect_ready() || xSemaphoreTake(operation_lock,0)!=pdTRUE)continue;
        credentials_t *creds=credential_work_alloc(sizeof(*creds));
        if(creds){memcpy(creds,&saved,sizeof(*creds));const char *error=connect_cloud(creds,0);if(!error){bool pending=creds->magic==CREDS_PENDING_MAGIC;creds->magic=CREDS_MAGIC;if(store(creds,0)){if(pending)muse_ble_setup_complete();printf("MUSE CLOUD_RECONNECTED\r\n");}else{muse_noise_stop();printf("MUSE CLOUD_STORAGE_FAILED\r\n");}}else printf("MUSE CLOUD_RECONNECT_FAILED\r\n");mbedtls_platform_zeroize(creds,sizeof(*creds));free(creds);}
        xSemaphoreGive(operation_lock);
    }
}
void muse_cloud_init(void)
{
    mbedtls_platform_zeroize(&saved,sizeof(saved));
    /* The BLE task reserves this gate and the worker releases it. A mutex
     * cannot cross task ownership; a binary semaphore can. */
    operation_lock=xSemaphoreCreateBinary();configASSERT(operation_lock);xSemaphoreGive(operation_lock);
    uint8_t *data=credential_work_alloc(sizeof(saved));
    if(data){
        size_t stored=0;
        size_t read=lfs_kv_get_blob(CREDS_KEY,data,sizeof(saved),&stored);
        if(read!=stored || !decode_credentials(&saved,data,read) || !endpoints_allowed(&saved))
            mbedtls_platform_zeroize(&saved,sizeof(saved));
        mbedtls_platform_zeroize(data,sizeof(saved));
        free(data);
    }
    if(saved.magic==CREDS_MAGIC){muse_ble_setup_complete();printf("MUSE CREDENTIALS_RESTORED\r\n");}
    else if(saved.magic==CREDS_PENDING_MAGIC)printf("MUSE PENDING_CREDENTIALS_RESTORED\r\n");
    provision_worker=xTaskCreateStatic(provision_task,"muse_provision",8192,NULL,5,provision_stack,&provision_tcb);
    configASSERT(provision_worker);
    configASSERT(xTaskCreateStatic(reconnect_task,"muse_reconnect",8192,NULL,4,reconnect_stack,&reconnect_tcb));
}
bool muse_cloud_saved_wifi(char ssid[33],char password[64])
{
    if(!saved.magic || revoked())return false;
    strcpy(ssid,saved.ssid);strcpy(password,saved.password);return true;
}
int muse_cloud_unpair(void)
{
    /* Also works during provisioning; the worker performs serialized deletion. */
    muse_cloud_revoke();return 0;
}
