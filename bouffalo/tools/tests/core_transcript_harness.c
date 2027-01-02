#include "pairing_transcript.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
static const char *field(const cJSON *v,const char *name)
{return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(v,name));}
int main(int argc,char **argv)
{
    if(argc!=2)return 2;
    cJSON *v=cJSON_Parse(argv[1]);if(!v)return 2;
    pairing_transcript_fields_t f={field(v,"device_id"),field(v,"node_id"),field(v,"mac"),
        field(v,"firmware_version"),field(v,"mobile_pub"),field(v,"device_pub"),
        field(v,"mobile_nonce"),field(v,"device_nonce")};
    const cJSON *epoch=cJSON_GetObjectItemCaseSensitive(v,"pairing_auth_epoch");
    char *transcript=pairing_transcript_build(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(v,"community")),
        epoch?epoch->valueint:0,field(v,"pairing_policy"),&f);
    if(transcript)fputs(transcript,stdout);
    free(transcript);cJSON_Delete(v);return 0;
}
