#include "muse_json.h"
#include <stdlib.h>
#include <string.h>

bool muse_json_depth_valid(const char *json)
{
    unsigned depth=0; bool quoted=false,escaped=false;
    if(!json) return false;
    for(const unsigned char *p=(const unsigned char *)json;*p;p++) {
        if(quoted) { if(escaped) escaped=false; else if(*p=='\\') escaped=true; else if(*p=='"') quoted=false; }
        else if(*p=='"') quoted=true;
        else if(*p=='{' || *p=='[') { if(++depth>32) return false; }
        else if(*p=='}' || *p==']') { if(!depth) return false; depth--; }
    }
    return !quoted && !depth;
}

cJSON *muse_json_parse(const char *json)
{
    if (!muse_json_depth_valid(json)) return NULL;
    /* A valid prefix must never hide trailing bytes or another message. */
    return cJSON_ParseWithOpts(json, NULL, true);
}

char *muse_json_print(const cJSON *value)
{
    if (!value) return NULL;
    /* SDK realloc cannot migrate a small OCRAM buffer to another heap.
     * Allocate each attempt independently and never shrink the final buffer.
     * Five spare bytes account for cJSON's documented print size margin. */
    for (size_t capacity = 256; capacity <= MUSE_JSON_PRINT_MAX; capacity *= 2) {
        char *text = malloc(capacity + 5);
        if (!text) return NULL;
        if (cJSON_PrintPreallocated((cJSON *)value, text, (int)capacity + 5, false)) {
            if (strlen(text) <= MUSE_JSON_PRINT_MAX) return text;
            free(text);
            return NULL;
        }
        free(text);
    }
    return NULL;
}
