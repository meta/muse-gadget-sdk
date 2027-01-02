#pragma once
#include <assert.h>
#include <stdint.h>
typedef uint32_t StackType_t;
typedef struct { int unused; } StaticTask_t;
#define configASSERT(x) assert(x)
#define taskENTER_CRITICAL() ((void)0)
#define taskEXIT_CRITICAL() ((void)0)
#define pdMS_TO_TICKS(ms) (ms)
#ifndef MUSE_TEST_NO_BUTTON
#define CONFIG_MUSE_PAIRING_BUTTON_ENABLED 1
#endif
#define CONFIG_MUSE_PAIRING_BUTTON_GPIO 33
#define CONFIG_MUSE_PAIRING_BUTTON_ACTIVE_HIGH 1

typedef void *TaskHandle_t;
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY 0xffffffffU
