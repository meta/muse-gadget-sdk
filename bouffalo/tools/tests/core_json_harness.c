#include <assert.h>
#include "muse_json.h"
int main(int argc, char **argv)
{
    if (argc == 1) {
        assert(!muse_json_parse(NULL));
        return 0;
    }
    cJSON *value = muse_json_parse(argv[1]);
    int valid = value != NULL;
    cJSON_Delete(value);
    return valid ? 0 : 1;
}
