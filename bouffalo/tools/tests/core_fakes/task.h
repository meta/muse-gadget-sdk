#pragma once
#include "FreeRTOS.h"
void vTaskDelay(unsigned milliseconds);
void *xTaskCreateStatic(void (*worker)(void *), const char *name, unsigned depth,
                       void *arg, unsigned priority, StackType_t *stack, StaticTask_t *tcb);

unsigned ulTaskNotifyTake(int clear,unsigned timeout);
void xTaskNotifyGive(TaskHandle_t task);
