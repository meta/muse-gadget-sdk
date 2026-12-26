#include "muse_pairing_button.h"
#include "muse_media.h"
#include "muse_platform.h"
#include "link_pairing.h"
#include "bflb_gpio.h"
#include "task.h"
#include <stdio.h>

#define BUTTON_GPIO CONFIG_MUSE_PAIRING_BUTTON_GPIO
#ifdef CONFIG_MUSE_PAIRING_BUTTON_ACTIVE_HIGH
#define BUTTON_ACTIVE_HIGH 1
#else
#define BUTTON_ACTIVE_HIGH 0
#endif
#define DEBOUNCE_US 40000LL
_Static_assert(BUTTON_GPIO>=0 && BUTTON_GPIO<=54,"Invalid pairing button GPIO");
#if defined(BL618DG)
_Static_assert(BUTTON_GPIO!=2 && (BUTTON_GPIO<4 || BUTTON_GPIO>12) && BUTTON_GPIO!=42 && BUTTON_GPIO!=48 && (BUTTON_GPIO<43 || BUTTON_GPIO>47),"Pairing button conflicts with display/audio/UART/flash");
#endif

typedef enum { BUTTON_IDLE, BUTTON_WAITING, BUTTON_CONFIRMED, BUTTON_CANCELLED } button_phase_t;
static struct bflb_device_s *gpio;
static StaticTask_t tcb;
static StackType_t stack[2048] __attribute__((section(".psram_noinit"),aligned(64)));
static uint32_t generation,event,confirmed_count;
static button_phase_t phase;
static bool released;

static bool pressed(void)
{
    bool high;
    if (!gpio) return false;
    if (!muse_media_button_read(BUTTON_GPIO, &high))
        high = bflb_gpio_read(gpio, BUTTON_GPIO) != 0;
    return high == (BUTTON_ACTIVE_HIGH != 0);
}
void muse_pairing_button_request(uint32_t token)
{
    if(!token)return;
    taskENTER_CRITICAL();generation=token;phase=BUTTON_WAITING;released=false;event++;muse_media_pairing(true);taskEXIT_CRITICAL();
}
void muse_pairing_button_confirmed(uint32_t token)
{
    taskENTER_CRITICAL();
    if(token && token==generation){phase=BUTTON_CONFIRMED;confirmed_count++;event++;}
    taskEXIT_CRITICAL();
}
cJSON *muse_pairing_button_status(void)
{
    cJSON *r=cJSON_CreateObject();if(!r)return NULL;
    taskENTER_CRITICAL();uint32_t token=generation,count=confirmed_count;button_phase_t state=phase;bool eligible=released;taskEXIT_CRITICAL();
    const char *names[]={"idle","waiting","confirmed","cancelled"};
    cJSON_AddNumberToObject(r,"gpio",BUTTON_GPIO);cJSON_AddBoolToObject(r,"active_high",BUTTON_ACTIVE_HIGH);
    cJSON_AddBoolToObject(r,"ready",gpio!=NULL);cJSON_AddBoolToObject(r,"pressed",pressed());
    cJSON_AddStringToObject(r,"phase",names[state]);cJSON_AddBoolToObject(r,"pending",state==BUTTON_WAITING);
    cJSON_AddBoolToObject(r,"released_after_prompt",eligible);cJSON_AddNumberToObject(r,"generation",token);
    cJSON_AddNumberToObject(r,"remaining_ms",state==BUTTON_WAITING?link_pairing_confirmation_remaining_ms(token):0);
    cJSON_AddNumberToObject(r,"confirmed_count",count);return r;
}
static void worker(void *unused)
{
    (void)unused;uint32_t seen=0,last_seconds=0;
    bool candidate=pressed(),eligible=false,consumed=false;
    int64_t changed=esp_timer_get_time();
    for(;;){
        taskENTER_CRITICAL();uint32_t token=generation,version=event;button_phase_t state=phase;
        muse_media_pairing(state==BUTTON_WAITING);taskEXIT_CRITICAL();
        bool raw=pressed();int64_t now=esp_timer_get_time();
        muse_media_boot_state(raw);
        if(version!=seen){
            seen=version;eligible=false;consumed=false;last_seconds=0;
            candidate=raw;changed=now;
            if(state==BUTTON_WAITING){
                printf("MUSE PAIRING_BUTTON_WAIT gpio=%u generation=%u\r\n",BUTTON_GPIO,token);
            }else if(state==BUTTON_CONFIRMED){
                printf("MUSE PAIRING_BUTTON_CONFIRMED generation=%u\r\n",token);
            }else if(state==BUTTON_CANCELLED){
                printf("MUSE PAIRING_BUTTON_CANCELLED generation=%u\r\n",token);
            }
        }
        if(state==BUTTON_WAITING){
            uint32_t remaining=link_pairing_confirmation_remaining_ms(token);
            if(!remaining){
                taskENTER_CRITICAL();if(generation==token && phase==BUTTON_WAITING){phase=BUTTON_CANCELLED;released=false;event++;}taskEXIT_CRITICAL();
            }else{
                uint32_t seconds=(remaining+999)/1000;
                if(seconds!=last_seconds){
                    printf("MUSE PAIRING_CONFIRM_REQUIRED gpio=%u remaining_seconds=%u\r\n",BUTTON_GPIO,seconds);
                    last_seconds=seconds;
                }
                if(raw!=candidate){candidate=raw;changed=now;}
                if(now-changed>=DEBOUNCE_US){
                    if(!raw){eligible=true;taskENTER_CRITICAL();if(generation==token && phase==BUTTON_WAITING)released=true;taskEXIT_CRITICAL();}
                    else if(eligible && !consumed){
                        consumed=true;
                        printf("MUSE PAIRING_BOOT_PRESS gpio=%u generation=%u\r\n",BUTTON_GPIO,token);
                        (void)muse_pairing_confirm_generation(token);
                    }
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
void muse_pairing_button_init(void)
{
#ifndef CONFIG_MUSE_PAIRING_BUTTON_ENABLED
    printf("MUSE PAIRING_BUTTON_UNCONFIGURED\r\n");
    return;
#endif
    gpio=bflb_device_get_by_name("gpio");configASSERT(gpio);
    /* Input only; the target configuration owns the GPIO and polarity. */
    bool high;
    if (!muse_media_button_read(BUTTON_GPIO, &high))
        bflb_gpio_init(gpio,BUTTON_GPIO,GPIO_INPUT|(BUTTON_ACTIVE_HIGH?GPIO_PULLDOWN:GPIO_PULLUP)|GPIO_SMT_EN);
    configASSERT(xTaskCreateStatic(worker,"muse_pair_key",2048,NULL,4,stack,&tcb));
    printf("MUSE PAIRING_BUTTON_READY gpio=%u active_high=%u debounce_ms=40\r\n",BUTTON_GPIO,BUTTON_ACTIVE_HIGH);
}
