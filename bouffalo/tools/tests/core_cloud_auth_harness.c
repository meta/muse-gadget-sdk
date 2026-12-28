/* Actual credential code with scripted HTTPS/Noise/storage boundaries. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "../../port/muse_cloud.c"

typedef struct { const char *path, *auth, *body; int status, rc; } reply_t;
static reply_t replies[3];
static unsigned count, cursor, writes, starts, stops;
static bool storage_failure, revoke_on_refresh;
char muse_node_id[48]="synthetic-node";
volatile bool muse_wifi_ready=true, muse_noise_active, muse_noise_connected;
bool muse_clock_ready(void) { return true; }
void vTaskDelay(unsigned ms) { (void)ms; }
bool link_pairing_extend_provisioning_deadline(uint32_t g) { return g==7; }
bool link_pairing_commit_provisioning(uint32_t g,bool (*commit)(void))
{ assert(g==7); return commit(); }
void muse_noise_stop(void) { stops++; muse_noise_active=muse_noise_connected=false; }
int muse_noise_start(const char *host,unsigned port,const char *id,const char *token,int tls)
{
    assert(!strcmp(host,"hatch.metaaivm.com") && port==443 && tls==1);
    assert(!strcmp(id,"synthetic-vm") && !strcmp(token,"synthetic-vm-token"));
    starts++; muse_noise_active=muse_noise_connected=true; return 0;
}
int lfs_kv_set_blob(const char *key,const void *data,size_t size)
{
    assert(!strcmp(key,CREDS_KEY) && data && size<sizeof(saved));
    credentials_t restored={0};
    assert(decode_credentials(&restored,data,size));
    assert(!strcmp(restored.access,"synthetic-new-access"));
    writes++; return storage_failure ? -1 : LFS_KV_OK;
}
int muse_https_json(const char *url,const char *method,const char *auth,
                    const char *body,char **response,int *status)
{
    assert(cursor<count); const reply_t *r=&replies[cursor++];
    char expected[256]; snprintf(expected,sizeof(expected),"https://api.muse.ai%s",r->path);
    assert(!strcmp(url,expected) && !strcmp(auth,r->auth));
    bool refresh=!strcmp(r->path,"/device_token/refresh");
    assert(!strcmp(method,refresh?"POST":"GET"));
    if(refresh) {
        cJSON *request=muse_json_parse(body); assert(request);
        assert(!strcmp(field(request,"device_id"),muse_node_id));
        assert(!strcmp(field(request,"sdk_token"),MUSE_SDK_TOKEN));
        cJSON_Delete(request);
        if(revoke_on_refresh) muse_cloud_revoke();
    } else assert(!body);
    *status=r->status; *response=NULL;
    if(r->body) {
        *response=malloc(strlen(r->body)+1); assert(*response);
        strcpy(*response,r->body);
    }
    return r->rc;
}
int main(int argc,char **argv)
{
    assert(argc==2);
    const char *scenario=argv[1];
    credentials_t creds={.magic=CREDS_MAGIC};
    strcpy(creds.access,"synthetic-old-access");
    strcpy(creds.refresh,"hatch_refresh:synthetic-old-refresh");
    strcpy(creds.api,"https://api.muse.ai");
    strcpy(creds.noise,"hatch.metaaivm.com");
    memcpy(&saved,&creds,sizeof(saved));
    replies[0]=(reply_t){"/fetch_vms","synthetic-old-access","{}",401,0};
    replies[1]=(reply_t){"/device_token/refresh","hatch_refresh:synthetic-old-refresh",
        "{\"access_token\":\"synthetic-new-access\",\"refresh_token\":\"synthetic-new-refresh\"}",200,0};
    replies[2]=(reply_t){"/fetch_vms","synthetic-new-access",
        "{\"vm_list\":[{\"vm_id\":\"synthetic-vm\",\"vm_auth_token\":\"synthetic-vm-token\",\"default\":true}]}",200,0};
    count=3;
    bool success=false, rotated=false, expect_revoked=false;
    uint32_t generation=0;
    const char *expected="auth_failed";
    unsigned expected_writes=0;
    if(!strcmp(scenario,"trial_report")) {
        generation=7;
        replies[0]=replies[1];
        replies[1]=replies[2];
        count=2;
        rotated=success=true;
    } else if(!strcmp(scenario,"invalid_api") || !strcmp(scenario,"invalid_noise")) {
        if (!strcmp(scenario,"invalid_api")) strcpy(creds.api,"https://api.muse.ai.invalid");
        else strcpy(creds.noise,"hatch.metaaivm.com:443");
        count=0;
        expected="error_server_host";
    } else if(!strcmp(scenario,"trial_refresh_failed") || !strcmp(scenario,"trial_refresh_ok")) {
        generation=7;
        rotated=true;
        success=!strcmp(scenario,"trial_refresh_ok");
        if(!success) replies[2].status=503;
    } else if(!strcmp(scenario,"preferred") || !strcmp(scenario,"missing_preferred")) {
        copy_preferred_vm(&creds, !strcmp(scenario,"preferred") ? "synthetic-vm" : "absent");
        replies[2].body="{\"vm_list\":["
            "{\"vm_id\":\"first\",\"vm_auth_token\":\"first-token\"},"
            "{\"vm_id\":\"synthetic-vm\",\"vm_auth_token\":\"synthetic-vm-token\"},"
            "{\"vm_id\":\"other\",\"vm_auth_token\":\"other-token\",\"default\":true}]}";
        if (!strcmp(scenario,"missing_preferred"))
            replies[2].body="{\"vm_list\":[{\"vm_id\":\"other\",\"vm_auth_token\":\"other-token\"},"
                "{\"vm_id\":\"synthetic-vm\",\"vm_auth_token\":\"synthetic-vm-token\",\"default\":true}]}";
        success=rotated=true;
        expected_writes=1;
    } else if(!strcmp(scenario,"expired_401") || !strcmp(scenario,"expired_403")) {
        if(!strcmp(scenario,"expired_403")) replies[0].status=403;
        success=rotated=true; expected_writes=1;
    } else if(!strcmp(scenario,"refresh_denied")) {
        replies[1].status=403; count=2;
    } else if(!strcmp(scenario,"refresh_revoked") || !strcmp(scenario,"trial_refresh_denied")) {
        replies[1].status=401; count=2;
        if(!strcmp(scenario,"trial_refresh_denied")) generation=7;
        else expect_revoked=true;
    } else if(!strcmp(scenario,"refresh_missing_field")) {
        replies[1].body="{\"access_token\":\"synthetic-new-access\"}"; count=2;
    } else if(!strcmp(scenario,"refresh_trailing_garbage")) {
        replies[1].body="{\"access_token\":\"x\",\"refresh_token\":\"y\"}junk"; count=2;
    } else if(!strcmp(scenario,"fetch_transport_failure")) {
        replies[0].rc=-1; count=1;
    } else if(!strcmp(scenario,"refresh_transport_failure")) {
        replies[1].rc=-1; count=2;
    } else if(!strcmp(scenario,"storage_failure")) {
        storage_failure=true; count=2; rotated=true;
        expected="error_storage"; expected_writes=1;
    } else if(!strcmp(scenario,"revoke_during_refresh")) {
        revoke_on_refresh=true; count=2; rotated=expect_revoked=true; expected="error_storage";
    } else if(!strcmp(scenario,"retry_still_unauthorized")) {
        replies[2].status=401; replies[2].body="{}"; rotated=true; expected_writes=1;
    } else if(!strcmp(scenario,"revoked_before_connect")) {
        muse_cloud_revoke(); expect_revoked=true; count=0; expected="error_pairing_unavailable";
    } else assert(!"unknown scenario");
    const char *error=connect_cloud(&creds,generation);
    assert(success ? error==NULL : error && !strcmp(error,expected));
    assert(cursor==count && writes==expected_writes && starts==(unsigned)success);
    assert(!strcmp(creds.access,rotated?"synthetic-new-access":"synthetic-old-access"));
    assert(!strcmp(creds.refresh,rotated?"synthetic-new-refresh":"hatch_refresh:synthetic-old-refresh"));
    bool persisted=expected_writes && !storage_failure;
    assert(!strcmp(saved.access,persisted?"synthetic-new-access":"synthetic-old-access"));
    if (!strcmp(scenario,"trial_report")) {
        assert(sdk_report_attempted && !writes);
        assert(store(&creds, generation) && writes==1);
        assert(!strcmp(saved.access, "synthetic-new-access"));
    }
    assert(revoked()==expect_revoked);
    if(expect_revoked) assert(!muse_noise_active && !muse_noise_connected && stops==1);
    return 0;
}
