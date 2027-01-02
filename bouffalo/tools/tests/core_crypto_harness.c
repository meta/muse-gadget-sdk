/* Real production pairing ECDH/HKDF/GCM against upstream public vectors.
 * Fake only the RTOS/time/RNG. Test vector keys never enter firmware builds. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "../../port/link_pairing.c"
static int64_t now=1000000;
SemaphoreHandle_t xSemaphoreCreateMutex(void){return (void *)1;}
int xSemaphoreTake(SemaphoreHandle_t h,unsigned timeout){(void)h;(void)timeout;return 1;}
int xSemaphoreGive(SemaphoreHandle_t h){(void)h;return 1;}
int64_t esp_timer_get_time(void){return now;}
void esp_fill_random(void *out,size_t len)
{
    /* Deterministic blinding only; no production RNG replacement. */
    unsigned char *p=out;for(size_t i=0;i<len;i++)p[i]=(unsigned char)(i+1);
}
static const char *field(const cJSON *v,const char *name)
{const char *s=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(v,name));assert(s);return s;}
static void decode(const cJSON *v,const char *name,uint8_t *out,size_t cap)
{size_t n=0;assert(base64url_decode(field(v,name),out,cap,&n));assert(n==cap);}
static void key_matches(const uint8_t *key,const char *hex)
{for(unsigned i=0;i<32;i++){unsigned b;assert(sscanf(hex+2*i,"%2x",&b)==1);assert(key[i]==b);}}
int main(int argc,char **argv)
{
    assert(argc==2);cJSON *v=cJSON_Parse(argv[1]);assert(v);
    link_pairing_init(field(v,"node_id"),field(v,"device_id"),field(v,"mac"),field(v,"firmware_version"),NULL);
    assert(mbedtls_mpi_read_string(&s_device_priv,16,field(v,"device_private_scalar_hex"))==0);
    decode(v,"mobile_pub",s_mobile_pub,sizeof(s_mobile_pub));
    decode(v,"device_pub",s_device_pub,sizeof(s_device_pub));
    decode(v,"mobile_nonce",s_mobile_nonce,sizeof(s_mobile_nonce));
    decode(v,"device_nonce",s_device_nonce,sizeof(s_device_nonce));
    decode(v,"transcript_hash",s_transcript_hash,sizeof(s_transcript_hash));
    assert(derive_session_keys());
    key_matches(s_rx_key,field(v,"mobile_tx_key_hex"));
    key_matches(s_tx_key,field(v,"mobile_rx_key_hex"));
    assert(!strcmp(s_session_id_b64,field(v,"session_id")));
    s_state=PAIRING_WAIT_CLIENT_FINISHED;s_deadline_us=now+60000000;
    cJSON *message=cJSON_CreateObject();assert(message);
    cJSON_AddStringToObject(message,"action","pairing_encrypted");
    cJSON_AddStringToObject(message,"session_id",s_session_id_b64);
    cJSON_AddStringToObject(message,"counter","0");
    cJSON_AddStringToObject(message,"ciphertext",field(v,"client_finished_ciphertext"));
    cJSON_AddStringToObject(message,"tag",field(v,"client_finished_tag"));
    char *plain=NULL;assert(!link_pairing_decrypt_command(message,&plain));
    assert(plain && !strcmp(plain,field(v,"client_finished_plaintext")));free(plain);
    uint32_t g=link_pairing_handle_client_finished();assert(g);
    assert(!link_pairing_confirm_session(g)); /* Never before prompt is armed. */
    assert(link_pairing_arm_confirmation(g));
    assert(!link_pairing_confirm_session(g+1)); /* Reject stale generation. */
    g=link_pairing_confirm_session(g);assert(g && link_pairing_session_confirmed());
    /* Exercise the real encrypted envelope printer with a large JSON record. */
    char large[2801]; memset(large,' ',2800); memcpy(large,"{}",2); large[2800]=0;
    /* Fill a scan result with SSIDs at the maximum escaped size. The MTU
     * budget must reject it without consuming the next record counter. */
    const size_t scan_capacity = (23 - 3 - 3) * 255;
    cJSON *scan = cJSON_CreateArray();
    assert(scan);
    char ssid[33];
    memset(ssid, '\x01', 32);
    ssid[32] = 0;
    for (unsigned i = 0; i < 24; ++i)
        assert(cJSON_AddItemToArray(scan, cJSON_CreateString(ssid)));
    char *escaped = muse_json_print(scan);
    assert(escaped && strstr(escaped, "\\u0001"));
    assert(strlen(escaped) > scan_capacity && strlen(escaped) * 4 / 3 + 160 < MUSE_JSON_PRINT_MAX);
    uint32_t record = 0;
    assert(!link_pairing_encrypt_json(escaped, g, scan_capacity, &record));
    assert(!record && s_tx_counter == 0);
    free(escaped);
    cJSON_Delete(scan);
    char *encoded = link_pairing_encrypt_json(large, g, scan_capacity, &record);
    assert(encoded && record && strlen(encoded) <= scan_capacity);
    cJSON *envelope=muse_json_parse(encoded); assert(envelope); free(encoded);
    uint8_t cipher[2800], opened[2800], record_tag[GCM_TAG_BYTES];
    size_t cipher_len=0;
    assert(base64url_decode(field(envelope,"ciphertext"),cipher,sizeof(cipher),&cipher_len));
    assert(cipher_len==2800); decode(envelope,"tag",record_tag,sizeof(record_tag));
    assert(aes_gcm_decrypt(s_tx_key,cipher,cipher_len,record_tag,1,0,opened));
    assert(!memcmp(opened,large,2800)); cJSON_Delete(envelope);
    assert(link_pairing_decrypt_command(message,&plain)); /* Replay. */
    assert(!plain);
    /* Recreate the record state and change only the authenticated tag. */
    s_rx_counter=0;s_state=PAIRING_WAIT_CLIENT_FINISHED;s_deadline_us=now+60000000;
    char *tag=cJSON_GetObjectItemCaseSensitive(message,"tag")->valuestring;
    tag[0]=tag[0]=='A'?'B':'A';
    assert(link_pairing_decrypt_command(message,&plain) && !plain);
    assert(!link_pairing_session_confirmed());
    s_state=PAIRING_READY;s_deadline_us=now-1;
    assert(!link_pairing_session_confirmed()); /* Expired session is unusable. */
    cJSON_Delete(message);cJSON_Delete(v);link_pairing_reset();return 0;
}
