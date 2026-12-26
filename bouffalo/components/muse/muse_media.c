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
void muse_media_boot_state(bool pressed)
{
    muse_input_boot_state(pressed);
}
bool muse_media_operation_current(uint32_t generation)
{
    return muse_tts_current(generation);
}

#ifdef CONFIG_MUSE_LOCAL_TTS
#include "shell.h"
#include <stdio.h>
#include <stdlib.h>

/* Configuration only; bench recording/playback controls remain diagnostic. */
static int tts_config_cli(int argc, char **argv)
{
    if (argc < 2 || argc > 3)
        return -1;
    cJSON *params = cJSON_CreateObject();
    if (!params)
        return -1;
    cJSON_AddStringToObject(params, "url", argv[1]);
    if (argc == 3)
        cJSON_AddBoolToObject(params, "automatic", atoi(argv[2]) != 0);
    cJSON *result = muse_tts_configure(params);
    cJSON_Delete(params);
    char *text = cJSON_PrintUnformatted(result);
    if (text) {
        printf("MUSE TTS_CONFIG %s\r\n", text);
        free(text);
    }
    int status = result ? 0 : -1;
    cJSON_Delete(result);
    return status;
}
SHELL_CMD_EXPORT_ALIAS(tts_config_cli, muse_tts_config, TTS endpoint and automatic flag);
#endif
