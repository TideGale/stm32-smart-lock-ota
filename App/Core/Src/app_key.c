#include "app_key.h"                                        // 本模块队列导出与声明
#include "periph_test.h"                                    // 复用已实测通过的 4x4 矩阵键盘消抖扫描函数
#include "lock.h"                                           // lock_beep 按键短滴反馈音
#include "ota_service.h"                                    // ota_uart_send_str 串口输出
#include "FreeRTOS.h"                                       // FreeRTOS 内核定义
#include "task.h"                                           // vTaskDelay / xTaskCreate
#include <stdio.h>                                          // snprintf 格式化按键日志

QueueHandle_t xKeyQueue = NULL;                             // 键盘事件队列（全局导出给密码任务消费）

static void vKeyTask(void *pvParameters)                    // 4x4 矩阵键盘扫描任务（15ms 节拍轮询）
{
	char msg[48];                                           // 串口日志拼接缓冲
	uint8_t r = 0U;                                         // 按下按键所在行号（0~3）
	uint8_t c = 0U;                                         // 按下按键所在列号（0~3）
	char key;                                               // 消抖确认后的键字符

	(void)pvParameters;                                     // 消除未用参数警告

	for (;;)                                                // 持续后台扫键
	{
		key = periph_keypad_poll(&r, &c);                   // 调底层 15ms 双次消抖扫描（无新按键返回 0）
		if (key != 0)                                       // 确实按稳了一个键
		{
			snprintf(msg, sizeof(msg),                      // 打印行列坐标与映射字符便于观察
				"[KEY] r=%u c=%u key='%c'\r\n",
				(unsigned int)r,
				(unsigned int)c,
				key);
			ota_uart_send_str(msg);                         // 输出按键日志
			xQueueSend(xKeyQueue, &key, 0U);                // 塞进按键队列（满了直接丢弃，绝不阻塞扫键）
			lock_beep(30U);                                 // 短滴 30ms 给用户按键反馈音
		}

		vTaskDelay(pdMS_TO_TICKS(15U));                     // 让出 CPU 15ms，刚好匹配底层扫描消抖周期
	}
}

void app_key_start(void)                                    // 初始化键盘队列并拉起扫键任务
{
	xKeyQueue = xQueueCreate(16U, sizeof(char));            // 建一个能暂存 16 个字符按键的队列
	xTaskCreate(vKeyTask, "KEY", 256U, NULL, 2U, NULL);     // 创建优先级 2 的扫键任务（1KB 栈够 printf/snprintf 用）
}
