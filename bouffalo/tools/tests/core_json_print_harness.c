/* Model SDK realloc refusing to grow a buffer in its original heap. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "muse_json.h"
static unsigned realloc_calls;
void *__wrap_realloc(void *ptr, size_t size)
{
    (void)ptr; (void)size; realloc_calls++; return NULL;
}
int main(void)
{
    cJSON *root=cJSON_CreateObject(), *networks=cJSON_AddArrayToObject(root,"networks");
    assert(root && networks);
    assert(cJSON_AddStringToObject(root,"type","wifi_scan_result"));
    for (unsigned i=0; i<64; i++) {
        cJSON *net=cJSON_CreateObject(); assert(net);
        assert(cJSON_AddStringToObject(net,"ssid","01234567890123456789012345678901"));
        assert(cJSON_AddNumberToObject(net,"rssi",-50));
        assert(cJSON_AddBoolToObject(net,"secure",1));
        assert(cJSON_AddItemToArray(networks,net));
    }
    assert(!cJSON_PrintUnformatted(root) && realloc_calls);
    unsigned before=realloc_calls;
    char *text=muse_json_print(root); assert(text && strlen(text)>4000 && strlen(text)<=8192);
    assert(realloc_calls==before);
    cJSON *roundtrip=muse_json_parse(text); assert(roundtrip);
    assert(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(roundtrip,"networks"))==64);
    free(text); cJSON_Delete(roundtrip); cJSON_Delete(root);
    char large[9001]; memset(large,'x',sizeof(large)-1); large[9000]=0;
    root=cJSON_CreateString(large); assert(root && !muse_json_print(root)); cJSON_Delete(root);
    assert(!muse_json_print(NULL) && realloc_calls==before);
    return 0;
}
