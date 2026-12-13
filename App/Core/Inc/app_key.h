#ifndef __APP_KEY_H                                         // 防止头文件被重复包含
#define __APP_KEY_H

#include "main.h"                                           // 基础定长整数类型
#include "FreeRTOS.h"                                       // FreeRTOS 内核定义
#include "queue.h"                                          // QueueHandle_t 队列类型

extern QueueHandle_t xKeyQueue;                             // 键盘任务往队列发按键字符，密码任务从队列取走处理

void app_key_start(void);                                   // 创建按键消息队列并启动键盘扫描任务

#endif
