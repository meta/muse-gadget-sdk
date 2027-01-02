#include "muse_control.h"
#include <string.h>

static int truthy(const cJSON *value)
{
    if(!value || cJSON_IsNull(value) || cJSON_IsFalse(value))return 0;
    if(cJSON_IsNumber(value))return value->valuedouble!=0;
    if(cJSON_IsString(value))return value->valuestring && *value->valuestring;
    if(cJSON_IsArray(value) || cJSON_IsObject(value))return value->child!=NULL;
    return 1;
}
muse_control_event_t muse_control_classify(const cJSON *message,const char *registration_id)
{
    if(!cJSON_IsObject(message))return MUSE_CONTROL_OTHER;
    const cJSON *id=cJSON_GetObjectItemCaseSensitive(message,"id");
    const cJSON *method=cJSON_GetObjectItemCaseSensitive(message,"method");
    if(registration_id && cJSON_IsString(id) && !strcmp(id->valuestring,registration_id) &&
       (!method || cJSON_IsNull(method))) {
        if(truthy(cJSON_GetObjectItemCaseSensitive(message,"error")) ||
           cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(message,"ok")))return MUSE_CONTROL_REJECTED;
        return MUSE_CONTROL_REGISTERED;
    }
    const cJSON *event=cJSON_GetObjectItemCaseSensitive(message,"event");
    if(cJSON_IsString(event) && (!strcmp(event->valuestring,"link.unpaired") ||
                               !strcmp(event->valuestring,"node.unpaired")))return MUSE_CONTROL_UNPAIRED;
    return MUSE_CONTROL_OTHER;
}

bool muse_control_heartbeat_registered(const cJSON *message,const char *registration_id)
{
    if(muse_control_classify(message,registration_id)!=MUSE_CONTROL_REGISTERED)return false;
    const cJSON *type=cJSON_GetObjectItemCaseSensitive(message,"type");
    const cJSON *result=cJSON_GetObjectItemCaseSensitive(message,"result");
    const cJSON *status=cJSON_GetObjectItemCaseSensitive(result,"status");
    return cJSON_IsString(type) && !strcmp(type->valuestring,"res") &&
           cJSON_IsString(status) && !strcmp(status->valuestring,"registered") &&
           !cJSON_GetObjectItemCaseSensitive(message,"error");
}
bool muse_control_heartbeat_due(bool registered,bool sent,uint64_t now_us,uint64_t last_sent_us)
{
    /* Muse official noise_control.h: immediate, then once per 24 hours.
     * WebSocket traffic does not postpone this application deadline. */
    return registered && (!sent || now_us-last_sent_us>=86400000000ULL);
}
