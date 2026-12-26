#include "muse_input.h"
#include "muse_input_gate.h"
#include "muse_audio.h"
#include "muse_tts.h"
#include "muse_platform.h"
#include "muse_display.h"
#include "private_config.h"
#include "bflb_gpio.h"
#include "task.h"
#include <string.h>
#ifndef MUSE_PTT_GPIO
#define MUSE_PTT_GPIO -1
#endif
#ifndef MUSE_PTT_ACTIVE_LOW
#define MUSE_PTT_ACTIVE_LOW 1
#endif
_Static_assert(MUSE_PTT_GPIO != CONFIG_MUSE_PAIRING_BUTTON_GPIO,
               "PTT GPIO conflicts with pairing confirmation");
_Static_assert(MUSE_PTT_GPIO >= -1 && MUSE_PTT_GPIO <= 54, "Invalid PTT GPIO");
_Static_assert(MUSE_PTT_GPIO != 2 && (MUSE_PTT_GPIO < 4 || MUSE_PTT_GPIO > 12) &&
                   MUSE_PTT_GPIO != 42 && MUSE_PTT_GPIO != 48,
               "PTT GPIO conflicts with display/audio/UART");
static StaticTask_t tcb;
static StackType_t stack[2048] __attribute__((section(".psram_noinit"), aligned(64)));
static volatile bool simulated, simulated_down, pressed, arming, started;
static volatile unsigned presses, releases;
static volatile bool boot_down, boot_ready, pairing_pending;
static volatile uint32_t input_epoch;
static const char *error = "";
static int64_t down_at, arm_deadline;
void muse_input_simulate(bool down)
{
    taskENTER_CRITICAL();
    simulated = true;
    simulated_down = down;
    taskEXIT_CRITICAL();
}
void muse_input_boot_state(bool down)
{
    taskENTER_CRITICAL();
    boot_down = down;
    boot_ready = true;
    taskEXIT_CRITICAL();
}
void muse_input_pairing(bool pending)
{
    taskENTER_CRITICAL();
    if (pending != pairing_pending) {
        pairing_pending = pending;
        input_epoch++;
    }
    taskEXIT_CRITICAL();
}
void muse_input_cancel(void)
{
    taskENTER_CRITICAL();
    simulated = false;
    simulated_down = false;
    input_epoch++;
    taskEXIT_CRITICAL();
}
cJSON *muse_input_status(void)
{
    cJSON *r = cJSON_CreateObject();
    if (!r)
        return NULL;
    const char *phase =
        (arming || (started && muse_audio_voice_capture() && !muse_audio_recording())) ? "preparing"
        : muse_audio_recording()                                                       ? "listening"
        : muse_tts_busy()                                                              ? "speaking"
        : muse_voice_busy()                                                            ? "thinking"
                                                                                       : "idle";
    cJSON_AddStringToObject(r, "phase", phase);
    cJSON_AddStringToObject(r, "last_error", error);
    cJSON_AddNumberToObject(r, "gpio", MUSE_PTT_GPIO);
    cJSON_AddBoolToObject(r, "active_low", MUSE_PTT_ACTIVE_LOW != 0);
    cJSON_AddBoolToObject(r, "gpio_enabled", MUSE_PTT_GPIO >= 0);
    cJSON_AddNumberToObject(r, "boot_gpio", CONFIG_MUSE_PAIRING_BUTTON_GPIO);
    cJSON_AddBoolToObject(r, "boot_ptt_enabled", true);
    cJSON_AddBoolToObject(r, "pairing_blocked", pairing_pending);
    cJSON_AddBoolToObject(r, "pressed", pressed);
    cJSON_AddBoolToObject(r, "simulated", simulated);
    cJSON_AddNumberToObject(r, "recording_ms", muse_audio_recording_ms());
    cJSON_AddNumberToObject(r, "presses", presses);
    cJSON_AddNumberToObject(r, "releases", releases);
    return r;
}
static void press(void)
{
    presses++;
    down_at = esp_timer_get_time();
    error = "";
    muse_voice_cancel();
    muse_tts_cancel();
    muse_audio_record_end(true);
    if (!muse_noise_connected) {
        error = "muse_offline";
        muse_display_audio_caption("Muse disconnected", 0, 2000, true);
        return;
    }
    arming = true;
    started = false;
    arm_deadline = down_at + 5000000;
    printf("MUSE PTT_DOWN source=%s\r\n", simulated ? "uart" : "gpio");
}
static void release(void)
{
    releases++;
    bool short_tap = esp_timer_get_time() - down_at < 300000 || muse_audio_recording_ms() < 300;
    if (started && muse_audio_voice_capture())
        muse_audio_record_end(short_tap);
    arming = false;
    started = false;
    printf("MUSE PTT_UP discarded=%u\r\n", short_tap ? 1U : 0U);
}
static void worker(void *unused)
{
    (void)unused;
    struct bflb_device_s *gpio = bflb_device_get_by_name("gpio");
    if (MUSE_PTT_GPIO >= 0)
        bflb_gpio_init(gpio, MUSE_PTT_GPIO,
                       GPIO_INPUT | (MUSE_PTT_ACTIVE_LOW ? GPIO_PULLUP : GPIO_PULLDOWN) |
                           GPIO_SMT_EN);
    muse_input_gate_t gate = {0};
    for (;;) {
        taskENTER_CRITICAL();
        bool software = simulated && simulated_down, boot = boot_down,
             blocked = pairing_pending || !boot_ready;
        uint32_t epoch = input_epoch;
        taskEXIT_CRITICAL();
        bool raw = software || boot ||
                   (MUSE_PTT_GPIO >= 0 &&
                    (bflb_gpio_read(gpio, MUSE_PTT_GPIO) == (MUSE_PTT_ACTIVE_LOW ? 0 : 1)));
        int event = muse_input_gate_step(&gate, raw, blocked, epoch, esp_timer_get_time());
        pressed = gate.down;
        if (event == MUSE_KEY_CANCEL) {
            arming = false;
            started = false;
            muse_audio_record_end(true);
            printf("MUSE PTT_CANCEL reason=pairing_or_cancel\r\n");
        } else if (event == MUSE_KEY_DOWN)
            press();
        else if (event == MUSE_KEY_UP)
            release();
        if (arming) {
            if (!pressed || esp_timer_get_time() > arm_deadline) {
                arming = false;
                error = "audio_unavailable";
            } else if (!muse_audio_busy() && !muse_voice_busy()) {
                cJSON *p = cJSON_CreateObject();
                cJSON_AddNumberToObject(p, "seconds", 15);
                cJSON *r = muse_audio_command("voice.record", p, NULL, 0);
                cJSON_Delete(p);
                if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "_async"))) {
                    started = true;
                    printf("MUSE PTT_RECORD_STARTED\r\n");
                } else
                    error = "record_start_failed";
                cJSON_Delete(r);
                arming = false;
            }
        }
        if (simulated && !simulated_down && !pressed)
            simulated = false;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
void muse_input_init(void)
{
    xTaskCreateStatic(worker, "muse_input", 2048, NULL, 4, stack, &tcb);
    printf("MUSE PTT_READY gpio=%d active_low=%u debounce_ms=40 boot_ptt=1\r\n", MUSE_PTT_GPIO,
           MUSE_PTT_ACTIVE_LOW ? 1U : 0U);
}
