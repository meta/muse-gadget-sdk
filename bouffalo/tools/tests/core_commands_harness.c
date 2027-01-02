#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "muse_commands.h"
int main(int argc, char **argv)
{
    cJSON *result;
    if (argc==1) result=muse_commands_schema();
    else {
        cJSON *message=cJSON_Parse(argv[1]);assert(message);
        muse_health_t health={123456789,7654321,true};
        result=muse_commands_invoke(cJSON_GetObjectItemCaseSensitive(message,"command"),
                                   cJSON_GetObjectItemCaseSensitive(message,"params"),&health);
        cJSON_Delete(message);
    }
    assert(result);
    char *json=cJSON_PrintUnformatted(result);assert(json);puts(json);
    free(json);cJSON_Delete(result);return 0;
}
