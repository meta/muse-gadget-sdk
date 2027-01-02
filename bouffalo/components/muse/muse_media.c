/* Optional hardware bundle; core code depends only on muse_media.h. */
#include "muse_media.h"
#include "muse_board.h"
#include "muse_audio.h"
#include "muse_display.h"
#include "muse_input.h"
#include "muse_tts.h"
#include <string.h>
bool muse_media_button_read(unsigned pin, bool *high)
{
    return muse_board_button_read(pin, high);
}
void muse_media_init(void)
{
    muse_voice_init();
    muse_display_init();
    muse_tts_init();
    muse_audio_init();
    muse_input_init();
}
void muse_media_register(cJSON *commands)
{
    muse_display_register_commands(commands);
    muse_audio_register_commands(commands);
}
bool muse_media_invoke(const char *command, cJSON *params, const char *id, uint32_t generation,
                       cJSON **result)
{
    if (!strncmp(command, "display.", 8)) {
        *result = muse_display_command(command, params, id, generation);
        return true;
    }
    if (!strncmp(command, "audio.", 6) || !strncmp(command, "voice.", 6)) {
        *result = muse_audio_command(command, params, id, generation);
        return true;
    }
    return false;
}
void muse_media_pairing(bool pending)
{
    muse_input_pairing(pending);
}
bool muse_media_operation_current(uint32_t generation)
{
    return muse_tts_current(generation);
}

#ifdef CONFIG_MUSE_LOCAL_TTS
#include "shell.h"
#include <stdio.h>
#include <stdlib.h>

/* Owner configuration is available on the local console. */
static int tts_config_cli(int argc, char **argv)
{
    if (argc < 2 || argc > 3 || (argc == 3 && strcmp(argv[2], "0") && strcmp(argv[2], "1"))) {
        puts("MUSE TTS_CONFIG {\"ok\":false,\"error\":\"usage: muse_tts_config URL [0|1]\"}");
        return -1;
    }
    cJSON *params = cJSON_CreateObject();
    if (!params)
        return -1;
    bool valid = cJSON_AddStringToObject(params, "url", argv[1]) &&
                 (argc < 3 || cJSON_AddBoolToObject(params, "automatic", argv[2][0] == '1'));
    cJSON *result = valid ? muse_tts_configure(params) : NULL;
    cJSON_Delete(params);
    cJSON *reply = cJSON_CreateObject();
    bool ok = result && reply && cJSON_AddTrueToObject(reply, "ok") &&
              cJSON_AddItemToObject(reply, "payload", result);
    if (!ok)
        cJSON_Delete(result);
    char *text = ok ? cJSON_PrintUnformatted(reply) : NULL;
    bool printed = text != NULL;
    if (printed) {
        printf("MUSE TTS_CONFIG %s\r\n", text);
        free(text);
    } else {
        puts("MUSE TTS_CONFIG {\"ok\":false,\"error\":\"requires an idle TTS service, a valid HTTPS URL and writable settings\"}");
    }
    cJSON_Delete(reply);
    return printed ? 0 : -1;
}
SHELL_CMD_EXPORT_ALIAS(tts_config_cli, muse_tts_config, TTS endpoint and automatic flag);
#endif
