/* Capability schema; feature gates match command handlers/build inputs. */
#include "muse_audio.h"
#include "muse_display.h"
#include <stdio.h>
static void advertise(cJSON *commands, const char *name, const char *description,
                      const char *parameter, const char *type)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "description", description);
    cJSON_AddNumberToObject(r, "timeout_ms", 150000);
    cJSON *required = cJSON_CreateObject();
    cJSON_AddItemToObject(r, "required", required);
    cJSON_AddItemToObject(r, "optional", cJSON_CreateObject());
    if (parameter) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "type", type);
        cJSON_AddItemToObject(required, parameter, p);
    }
    cJSON_AddItemToObject(commands, name, r);
}
void muse_audio_register_commands(cJSON *commands)
{
    advertise(commands, "audio.status",
              "Read speaker/microphone readiness and recording/playback diagnostics.", NULL, NULL);
    advertise(
        commands, "audio.play_url",
        "Play HTTP(S) MP3 or PCM16 WAV at its native sample rate. Supported rates: 8, 11.025, 12, "
        "16, 22.05, 24, 32, 44.1 and 48 kHz; mono/stereo; max 2 MiB / 120 seconds. Both stereo "
        "channels are averaged for the mono speaker. Cannot record concurrently.",
        "url", "string");
    advertise(commands, "audio.stop", "Stop an active recording or playback operation.", NULL,
              NULL);
    advertise(commands, "audio.set_volume", "Set speaker volume, 0-100.", "volume", "integer");
    advertise(commands, "audio.set_output",
              "Route sound to the board speaker or headphones while idle.", "output", "string");
    advertise(commands, "voice.record",
              "Record 1-15 seconds, send the voice note to this paired Muse account, then show "
              "Muse's text reply on the screen. Start only on the user's explicit request; let "
              "them speak after recording starts. Spoken replies require a separate TTS provider.",
              "seconds", "integer");
    advertise(commands, "voice.status",
              "Read voice-note upload/reply status. Voice uses timed/push-to-talk half duplex; no "
              "wake word or AEC.",
              NULL, NULL);
    advertise(commands, "voice.cancel", "Cancel the active voice recording or turn.", NULL, NULL);
    advertise(commands, "voice.start",
              "Press push-to-talk: stop current playback, start a bounded voice recording. Speak "
              "when the screen shows recording; call voice.end to release and send.",
              NULL, NULL);
    advertise(commands, "voice.end",
              "Release push-to-talk and upload the recorded question. Short taps are discarded.",
              NULL, NULL);
#ifdef CONFIG_MUSE_LOCAL_TTS
    advertise(commands, "voice.say",
              "Queue text for the configured local TTS service and play its speech. Query "
              "voice.status for completion/errors.",
              "text", "string");
    advertise(commands, "voice.configure_tts",
              "Configure a local HTTP(S) TTS endpoint returning audio_url. Settings persist across "
              "reboots.",
              "url", "string");
    cJSON *automatic = cJSON_CreateObject();
    cJSON_AddStringToObject(automatic, "type", "boolean");
    cJSON_AddItemToObject(
        cJSON_GetObjectItemCaseSensitive(
            cJSON_GetObjectItemCaseSensitive(commands, "voice.configure_tts"), "optional"),
        "automatic", automatic);
#endif
}
static void add_command(cJSON *commands, const char *name, const char *description,
                        const char *parameter)
{
    cJSON *c = cJSON_CreateObject(), *required = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "description", description);
    cJSON_AddItemToObject(c, "required", required);
    cJSON_AddItemToObject(c, "optional", cJSON_CreateObject());
    if (parameter) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "type", "string");
        cJSON_AddItemToObject(required, parameter, p);
    }
    cJSON_AddItemToObject(commands, name, c);
}
void muse_display_register_commands(cJSON *commands)
{
    if (!muse_display_ready())
        return;
    char draw_url[320];
    snprintf(draw_url, sizeof(draw_url),
             "Download and display a baseline JPEG or big-endian RGB565 on the %ux%u colour screen. "
             "Raw rows are %u bytes. JPEG scales 1/2, 1/4 or 1/8 to fit. HTTP(S) accepted. Replies "
             "after the image is drawn. Image remains until another display command.",
             (unsigned)MUSE_SCREEN_WIDTH, (unsigned)MUSE_SCREEN_HEIGHT, (unsigned)MUSE_SCREEN_WIDTH * 2U);
    add_command(commands, "display.draw_url", draw_url, "url");
    cJSON *c = cJSON_GetObjectItemCaseSensitive(commands, "display.draw_url"),
          *row = cJSON_CreateObject();
    cJSON_AddStringToObject(row, "type", "integer");
    cJSON_AddStringToObject(row, "description", "Top row; -1 centres JPEG vertically. Default -1.");
    cJSON_AddItemToObject(cJSON_GetObjectItemCaseSensitive(c, "optional"), "row", row);
    cJSON_AddNumberToObject(c, "timeout_ms", 90000);
    add_command(commands, "display.show_animation",
                "Return to the animated Muse eyes, clock and connection status page.", NULL);
    add_command(commands, "display.show_text",
                "Show UTF-8 text on the screen. Supports ASCII and GB2312 Chinese characters, with "
                "line wrapping. Text remains until another display command.",
                "text");
    add_command(commands, "display.clear",
                "Clear the screen. Optional color is #RRGGBB, default black.", NULL);
    add_command(commands, "display.status",
                "Read screen resolution, current mode, refresh count and last image dimensions.",
                NULL);
    const char *names[] = {"display.show_text", "display.clear"};
    for (unsigned i = 0; i < 2; i++) {
        cJSON *opt = cJSON_GetObjectItemCaseSensitive(
                  cJSON_GetObjectItemCaseSensitive(commands, names[i]), "optional"),
              *color = cJSON_CreateObject();
        cJSON_AddStringToObject(color, "type", "string");
        cJSON_AddStringToObject(color, "description", "Colour as #RRGGBB.");
        cJSON_AddItemToObject(opt, "color", color);
    }
}
