#ifndef __APP_OLED_H                                        // 防止头文件被重复包含
#define __APP_OLED_H

#include "main.h"                                           // I2C_HandleTypeDef 句柄定义

void app_oled_start(I2C_HandleTypeDef *hi2c);               // 初始化 SSD1306 并启动 5 行界面刷新任务

#endif
