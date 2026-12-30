#include "muse_input.h"
#include "muse_input_gate.h"
#include "muse_audio.h"
#include "muse_tts.h"
#include "muse_platform.h"
#include "muse_display.h"
#include "private_config.h"
#include "bflb_gpio.h"
#include "task.h"
#ifndef MUSE_PTT_GPIO
#define MUSE_PTT_GPIO -1
#endif
#ifndef MUSE_PTT_ACTIVE_LOW
#define MUSE_PTT_ACTIVE_LOW 1
#endif
_Static_assert(MUSE_PTT_GPIO != CONFIG_MUSE_PAIRING_BUTTON_GPIO,
               "PTT GPIO conflicts with pairing confirmation");
#if defined(BL616CL)
/* AVE V10: GPIO0-2, 4-7 and 11-20 serve the LCD and codec. GPIO34/35 are UART0. */
_Static_assert(MUSE_PTT_GPIO >= -1 && MUSE_PTT_GPIO <= 36, "Invalid PTT GPIO");
_Static_assert((MUSE_PTT_GPIO < 0 || MUSE_PTT_GPIO > 2) &&
                   (MUSE_PTT_GPIO < 4 || MUSE_PTT_GPIO > 7) &&
                   (MUSE_PTT_GPIO < 11 || MUSE_PTT_GPIO > 20) &&
                   MUSE_PTT_GPIO != 34 && MUSE_PTT_GPIO != 35,
               "PTT GPIO conflicts with display/audio/UART");
#else
_Static_assert(MUSE_PTT_GPIO >= -1 && MUSE_PTT_GPIO <= 54, "Invalid PTT GPIO");
_Static_assert(MUSE_PTT_GPIO != 2 && (MUSE_PTT_GPIO < 4 || MUSE_PTT_GPIO > 12) &&
                   MUSE_PTT_GPIO != 42 && MUSE_PTT_GPIO != 48,
               "PTT GPIO conflicts with display/audio/UART");
#endif
static StaticTask_t tcb;
static StackType_t stack[2048] __attribute__((section(".psram_noinit"), aligned(64)));
static volatile bool pressed, arming, started;
static volatile unsigned presses, releases;
static volatile bool pairing_pending;
static volatile uint32_t input_epoch;
static const char *error = "";
static int64_t down_at, arm_deadline;
void muse_input_pairing(bool pending)
{
    taskENTER_CRITICAL();
    if (pending != pairing_pending) {
        pairing_pending = pending;
        input_epoch++;
        if (pending && muse_audio_voice_capture())
            muse_audio_record_end(true);
    }
    taskEXIT_CRITICAL();
}
void muse_input_cancel(void)
{
    taskENTER_CRITICAL();
    input_epoch++;
    taskEXIT_CRITICAL();
}
/* The audio start path holds the same critical section as pairing and cancel. */
bool muse_input_capture_allowed(uint32_t epoch)
{
    return !pairing_pending && epoch == input_epoch;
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
    cJSON_AddBoolToObject(r, "pairing_blocked", pairing_pending);
    cJSON_AddBoolToObject(r, "pressed", pressed);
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
    printf("MUSE PTT_DOWN source=gpio\r\n");
}
static void release(void)
{
    releases++;
    bool short_tap = esp_timer_get_time() - down_at < 300000 || muse_audio_recorded_ms() < 300;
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
        bool blocked = pairing_pending;
        uint32_t epoch = input_epoch;
        taskEXIT_CRITICAL();
        bool raw = MUSE_PTT_GPIO >= 0 &&
                   bflb_gpio_read(gpio, MUSE_PTT_GPIO) == (MUSE_PTT_ACTIVE_LOW ? 0 : 1);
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
                if (muse_audio_record_start(epoch)) {
                    started = true;
                    printf("MUSE PTT_RECORD_STARTED\r\n");
                } else
                    error = "record_start_failed";
                arming = false;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
void muse_input_init(void)
{
    xTaskCreateStatic(worker, "muse_input", 2048, NULL, 4, stack, &tcb);
    printf("MUSE PTT_READY gpio=%d active_low=%u debounce_ms=40\r\n", MUSE_PTT_GPIO,
           MUSE_PTT_ACTIVE_LOW ? 1U : 0U);
}
