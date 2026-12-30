#include "muse_target.h"
#include "muse_commands.h"
#include <string.h>

static cJSON *command_error(const char *code, const char *message)
{
    cJSON *result = cJSON_CreateObject();
    if (!result)
        return NULL;
    cJSON *error = cJSON_AddObjectToObject(result, "error");
    if (!error || !cJSON_AddBoolToObject(result, "ok", false) ||
        !cJSON_AddStringToObject(error, "code", code) ||
        !cJSON_AddStringToObject(error, "message", message)) {
        cJSON_Delete(result);
        return NULL;
    }
    return result;
}

static bool add_empty_command(cJSON *commands, const char *name, const char *description)
{
    cJSON *command = cJSON_AddObjectToObject(commands, name);
    return command && cJSON_AddStringToObject(command, "description", description) &&
           cJSON_AddObjectToObject(command, "required") &&
           cJSON_AddObjectToObject(command, "optional");
}

static const char device_guide[] =
    "# " MUSE_MODEL_NAME "\n\n"
    "A Wi-Fi Muse gadget. The device reports its network and runtime status. "
    "If it becomes unresponsive, restart the board and allow it to reconnect.\n"
#ifdef CONFIG_MUSE_MEDIA
    "\nWhen the display and audio hardware are ready, the screen can show Muse replies. "
    "Use the dedicated physical push-to-talk button to record and send a question. "
    "Recording and playback cannot run at the same time.\n"
#endif
#ifdef CONFIG_MUSE_LOCAL_TTS
    "\nSpoken replies require a configured, reachable text-to-speech service. "
    "Text replies can still appear if the speech service is unavailable.\n"
#endif
#ifdef CONFIG_MUSE_HOME_LINK
    "\nHome Link provides IPv4 access to the board's local network. "
    "Devices on that network retain their own access requirements.\n"
#endif
    ;

_Static_assert(sizeof(device_guide) - 1 <= 2048, "SDK device guide exceeds 2048 bytes");

static cJSON *device_guide_result(void)
{
    cJSON *result = cJSON_CreateObject();
    if (!result)
        return NULL;
    cJSON *payload = cJSON_AddObjectToObject(result, "payload");
    if (!payload || !cJSON_AddBoolToObject(result, "ok", true) ||
        !cJSON_AddStringToObject(payload, "format", "markdown") ||
        !cJSON_AddStringToObject(payload, "guide", device_guide)) {
        cJSON_Delete(result);
        return NULL;
    }
    return result;
}

cJSON *muse_commands_schema(void)
{
    cJSON *commands = cJSON_CreateObject();
    if (!commands)
        return NULL;
    if (!add_empty_command(commands, "device.guide", "Read the device usage guide.") ||
        !add_empty_command(commands, "device.health",
                           "Report " MUSE_CHIP_NAME
                           " uptime in milliseconds, free heap bytes and Wi-Fi status.")) {
        cJSON_Delete(commands);
        return NULL;
    }
    return commands;
}

cJSON *muse_commands_invoke(const cJSON *command, const cJSON *params, const muse_health_t *health)
{
    if (!cJSON_IsString(command) || !command->valuestring || !*command->valuestring)
        return command_error("invalid_command", "command must be a nonempty string");
    if (!strcmp(command->valuestring, "device.guide")) {
        if (params && (!cJSON_IsObject(params) || cJSON_GetArraySize(params)))
            return command_error("invalid_params", "device.guide takes an empty parameter object");
        return device_guide_result();
    }
    if (strcmp(command->valuestring, "device.health"))
        return command_error("unsupported_command", "Unsupported command");
    if (params && (!cJSON_IsObject(params) || cJSON_GetArraySize(params)))
        return command_error("invalid_params", "device.health takes an empty parameter object");
    if (!health)
        return command_error("unavailable", "Device health is unavailable");
    cJSON *result = cJSON_CreateObject();
    if (!result)
        return NULL;
    cJSON *payload = cJSON_AddObjectToObject(result, "payload");
    if (!payload || !cJSON_AddBoolToObject(result, "ok", true) ||
        !cJSON_AddStringToObject(payload, "chip", MUSE_CHIP_NAME) ||
        !cJSON_AddNumberToObject(payload, "uptime_ms", (double)health->uptime_ms) ||
        !cJSON_AddNumberToObject(payload, "free_heap", health->free_heap) ||
        !cJSON_AddBoolToObject(payload, "wifi", health->wifi)) {
        cJSON_Delete(result);
        return NULL;
    }
    return result;
}
