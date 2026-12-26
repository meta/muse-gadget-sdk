#pragma once
#include <stdint.h>
struct bflb_device_s { int unused; };
#define GPIO_INPUT 1
#define GPIO_PULLDOWN 2
#define GPIO_PULLUP 4
#define GPIO_SMT_EN 8
struct bflb_device_s *bflb_device_get_by_name(const char *name);
int bflb_gpio_read(struct bflb_device_s *device, unsigned pin);
void bflb_gpio_init(struct bflb_device_s *device, unsigned pin, uint32_t flags);
