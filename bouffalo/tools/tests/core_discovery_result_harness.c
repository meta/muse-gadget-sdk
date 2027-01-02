/* Host check: device.discover data reaches link.result inside payload. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "discovery_result_impl.h"

static cJSON *field(const cJSON *object, const char *name)
{
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

int main(void)
{
    cJSON *scan = cJSON_Parse("{\"ok\":true,\"complete\":true,"
                              "\"observations\":[{\"ip\":\"10.0.0.2\"}]}");
    assert(scan);
    cJSON *result = discovery_result(scan);
    assert(cJSON_IsTrue(field(result, "ok")));
    assert(!field(result, "observations"));
    cJSON *payload = field(result, "payload");
    assert(cJSON_IsTrue(field(payload, "complete")));
    assert(cJSON_GetArraySize(field(payload, "observations")) == 1);
    cJSON_Delete(result);

    /* A scan that ran out of memory still gets an answer. */
    result = discovery_result(NULL);
    assert(cJSON_IsFalse(field(result, "ok")));
    assert(!strcmp(field(field(result, "error"), "code")->valuestring, "out_of_memory"));
    assert(!field(result, "payload"));
    cJSON_Delete(result);

    puts("DISCOVERY_RESULT_PASS");
    return 0;
}
