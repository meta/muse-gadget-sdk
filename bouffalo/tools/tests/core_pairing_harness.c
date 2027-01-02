/* Compile the production worker with deterministic GPIO/time and no screen. */
#include <assert.h>
#include <setjmp.h>
#include <string.h>
#include "muse_pairing_button.h"
#include "muse_platform.h"
#include "bflb_gpio.h"

static jmp_buf stopped;
static unsigned now_ms, confirmations, confirmed_at, confirmed_generation;
static const char *scenario;
static void (*worker_fn)(void *);
static struct bflb_device_s device;
static bool button_level(void)
{
    if (!strcmp(scenario, "held")) return now_ms < 100 || now_ms >= 200;
    if (!strcmp(scenario, "bounce"))
        return (now_ms >= 100 && now_ms < 110) ||
               (now_ms >= 120 && now_ms < 130) || now_ms >= 140;
    return now_ms >= 100;
}
struct bflb_device_s *bflb_device_get_by_name(const char *name)
{ assert(!strcmp(name,"gpio")); return &device; }
int bflb_gpio_read(struct bflb_device_s *dev, unsigned pin)
{ assert(dev == &device && pin == 33); return button_level(); }
void bflb_gpio_init(struct bflb_device_s *dev, unsigned pin, uint32_t flags)
{ assert(dev == &device && pin == 33 && flags == (GPIO_INPUT|GPIO_PULLDOWN|GPIO_SMT_EN)); }
void *xTaskCreateStatic(void (*fn)(void *), const char *name, unsigned depth,
                       void *arg, unsigned priority, StackType_t *stack, StaticTask_t *tcb)
{ (void)name;(void)depth;(void)arg;(void)priority;(void)stack;worker_fn=fn;return tcb; }
int64_t esp_timer_get_time(void) { return (int64_t)now_ms*1000; }
uint32_t link_pairing_confirmation_remaining_ms(uint32_t generation)
{
    (void)generation;
    return !strcmp(scenario,"expired") && now_ms >= 80 ? 0 : 60000-now_ms;
}
bool muse_pairing_confirm_generation(uint32_t generation)
{
    confirmations++;confirmed_at=now_ms;confirmed_generation=generation;
    muse_pairing_button_confirmed(generation);return true;
}
void vTaskDelay(unsigned ms)
{
    now_ms+=ms;
    if (!strcmp(scenario,"superseded") && now_ms==120) muse_pairing_button_request(2);
    if (now_ms >= 350) longjmp(stopped,1);
}
int main(int argc, char **argv)
{
    assert(argc==2);scenario=argv[1];muse_pairing_button_init();
    muse_pairing_button_request(1);
    if (!strcmp(scenario,"unconfigured")) {
        assert(!worker_fn && !confirmations);
        cJSON *state=muse_pairing_button_status();assert(state);
        assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(state,"ready")));
        assert(!strcmp(cJSON_GetObjectItemCaseSensitive(state,"phase")->valuestring,"waiting"));
        cJSON_Delete(state);
        return 0;
    }
    if (!setjmp(stopped)) worker_fn(NULL);
    if (!strcmp(scenario,"expired") || !strcmp(scenario,"superseded")) {
        assert(!confirmations);
    } else {
        assert(confirmations==1 && confirmed_generation==1);
        unsigned expected=!strcmp(scenario,"held")?240:!strcmp(scenario,"bounce")?180:140;
        assert(confirmed_at==expected);
    }
    cJSON *state=muse_pairing_button_status();assert(state);
    assert(cJSON_GetObjectItemCaseSensitive(state,"confirmed_count")->valuedouble==confirmations);
    cJSON_Delete(state);
    return 0;
}
