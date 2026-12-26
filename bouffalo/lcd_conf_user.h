#pragma once
#if defined(BL616CL)
#include "board_bl616cl_ave_v10/lcd_conf_user.h"
#else
#define LCD_DSI_EK79007_WKS70WSV114
#define EK79007_WKS70WSV114_LANE_NUM 2
#define EK79007_WKS70WSV114_FB_MODE 0
#define LCD_RESET_PIN GPIO_PIN_2
#endif
