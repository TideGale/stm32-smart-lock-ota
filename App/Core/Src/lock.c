#include "lock.h"                                           // 本模块状态宏与函数声明
#include "ota_service.h"                                    // ota_uart_send_str 串口日志输出
#include "FreeRTOS.h"                                       // FreeRTOS 内核定义
#include "task.h"                                           // vTaskDelay / xTaskGetTickCount / xTaskCreate
#include "semphr.h"                                         // 互斥信号量，保证多路开锁不打架
#include <stdio.h>                                          // snprintf 拼装调试日志

#define LOCK_ON_LEVEL       GPIO_PIN_SET                    // PE0 输出高电平时继电器吸合开锁
#define LOCK_OFF_LEVEL      GPIO_PIN_RESET                  // PE0 输出低电平时继电器断开落锁
#define LOCK_OPEN_MS        3000U                           // 正常开锁保持 3 秒自动关锁
#define LOCK_OPEN_MAX_MS    5000U                           // 硬上限 5 秒强制断电，防止电磁锁线圈过热烧毁

static uint8_t s_state = LOCK_STATE_CLOSED;                 // 当前锁体状态（0 关，1 开）
static uint32_t s_deadline = 0U;                            // 本次开锁计划自动关闭的系统节拍时刻
static uint32_t s_on_tick = 0U;                             // 本次继电器开始通电的时间点（算硬上限用）
static uint8_t s_last_src = 0U;                             // 最近一次是谁开的锁
static uint32_t s_open_count = 0U;                          // 累计开锁次数统计
static uint8_t s_door_state = 0U;                           // 门磁 PC6 最近一次稳定电平
static SemaphoreHandle_t s_lock_mutex = NULL;               // 开锁请求互斥量，防指纹/密码/网络同时并发

static const char *src_name(uint8_t src)                    // 把开锁来源编号转成人话缩写
{
	switch (src)                                            // 按来源编号分类
	{
		case SRC_PASS: return "PASS";                       // 密码开锁
		case SRC_FP:   return "FP";                         // 指纹开锁
		case SRC_NET:  return "NET";                        // 远程网络开锁
		default:       return "-";                          // 未知或开机初态
	}
}

static void lock_hw(uint8_t on)                             // 硬件输出抽象层：换锁体只改这一处电平逻辑
{
	HAL_GPIO_WritePin(LOCK_IN_GPIO_Port, LOCK_IN_Pin, on ? LOCK_ON_LEVEL : LOCK_OFF_LEVEL);  // 控制 PE0 引脚电平
}

static void lock_hw_on(void)                                // 打开 PE0 开锁脉冲并打印日志
{
	lock_hw(1U);                                            // 拉高 PE0 让继电器吸合
	ota_uart_send_str("[LOCK] hw=ON (PE0 high)\r\n");       // 串口输出硬件开锁状态
}

static void lock_hw_off(void)                               // 关闭 PE0 落锁并打印日志
{
	lock_hw(0U);                                            // 拉低 PE0 释放继电器
	ota_uart_send_str("[LOCK] hw=OFF (PE0 low)\r\n");       // 串口输出硬件落锁状态
}

void lock_beep(uint32_t ms)                                 // 任务环境下驱动蜂鸣器 PD9 短响指定毫秒
{
	HAL_GPIO_WritePin(BEEP_GPIO_Port, BEEP_Pin, GPIO_PIN_SET);  // PD9 输出高电平发声
	vTaskDelay(pdMS_TO_TICKS(ms));                          // 阻塞出让 CPU，不影响其他任务
	HAL_GPIO_WritePin(BEEP_GPIO_Port, BEEP_Pin, GPIO_PIN_RESET);  // PD9 拉低闭嘴
}

void lock_open(uint32_t ms)                                 // 通电开锁 ms 毫秒（超 5 秒硬钳制）
{
	char msg[96];                                           // 串口日志拼接区
	uint32_t now = xTaskGetTickCount();                     // 取当前 FreeRTOS 节拍

	if (ms > LOCK_OPEN_MAX_MS)                              // 绝不允许超过 5 秒保护上限
	{
		ms = LOCK_OPEN_MAX_MS;                              // 钳制到 5000ms
	}

	if (s_state == LOCK_STATE_OPEN)                         // 如果门锁正开着又来开锁请求
	{
		uint32_t cap = s_on_tick + pdMS_TO_TICKS(LOCK_OPEN_MAX_MS);  // 算本轮绝对不能越过的最大关断时刻

		s_deadline = now + pdMS_TO_TICKS(ms);               // 尝试往后顺延关锁时间
		if ((int32_t)(s_deadline - cap) > 0)                // 顺延不能突破 5 秒总硬上限
		{
			s_deadline = cap;                               // 顶格卡死在硬上限
		}

		snprintf(msg, sizeof(msg), "[LOCK] extend %lu ms\r\n", (unsigned long)ms);  // 打印顺延提示
		ota_uart_send_str(msg);                             // 发串口日志
		return;                                             // 已经吸合就不重复计数了
	}

	lock_hw_on();                                           // 吸合 PE0 继电器开锁
	s_state = LOCK_STATE_OPEN;                              // 状态切为 OPEN
	s_on_tick = now;                                        // 记住开始通电的基准时刻
	s_deadline = now + pdMS_TO_TICKS(ms);                   // 设定正常自动关闭时刻

	if (s_last_src != 0U)                                   // 业务合法开锁才累加开锁次数
	{
		s_open_count++;                                     // 总开锁次数加 1
		snprintf(msg, sizeof(msg),                          // 打印来源和累计次数
			"[LOCK] state=OPEN count=%lu src=%s\r\n",
			(unsigned long)s_open_count,
			src_name(s_last_src));
		ota_uart_send_str(msg);                             // 发串口日志
	}
}

void lock_close(void)                                       // 关锁并切回 CLOSED 状态
{
	if (s_state == LOCK_STATE_CLOSED)                       // 本来就是关着的就不反复操作
	{
		return;                                             // 直接返回
	}

	lock_hw_off();                                          // 拉低 PE0 断开继电器
	s_state = LOCK_STATE_CLOSED;                            // 状态改回已关闭
	ota_uart_send_str("[LOCK] state=CLOSED\r\n");           // 打印落锁日志
}

uint8_t lock_is_open(void)                                  // 返回是否正处于开锁态
{
	return (s_state == LOCK_STATE_OPEN) ? 1U : 0U;          // 1 表示开锁中
}

uint8_t lock_get_state(void)                                // 读取当前锁状态宏
{
	return s_state;                                         // 返回 LOCK_STATE_CLOSED / OPEN
}

uint8_t lock_get_last_src(void)                             // 读取最后一次开锁来源
{
	return s_last_src;                                      // 返回 SRC_*
}

uint32_t lock_get_open_count(void)                          // 读取累计开锁次数
{
	return s_open_count;                                    // 返回次数
}

uint16_t lock_get_remain_s(void)                            // 计算开锁倒计时剩余秒数（向上取整）
{
	uint32_t left_ms;                                       // 剩余毫秒数
	uint32_t now;                                           // 当前节拍

	if (s_state != LOCK_STATE_OPEN)                         // 锁已经关了就是 0 秒
	{
		return 0U;                                          // 返回 0
	}

	now = xTaskGetTickCount();                              // 读当前节拍
	if ((int32_t)(s_deadline - now) <= 0)                   // 已经到点正准备关
	{
		return 0U;                                          // 返回 0
	}

	left_ms = (s_deadline - now) * portTICK_PERIOD_MS;      // 节拍差换算成毫秒
	return (uint16_t)((left_ms + 999U) / 1000U);            // 向上取整成秒，3 秒倒计时从 3 跳到 1
}

uint8_t lock_get_door_state(void)                           // 读取门磁 PC6 当前状态
{
	return s_door_state;                                    // 返回 0 或 1
}

void lock_request(uint8_t src)                              // 密码/指纹/网络三路统一开锁入口
{
	char msg[64];                                           // 串口日志拼接区

	if (s_lock_mutex == NULL)                               // 万一互斥量还没创建就直接开
	{
		s_last_src = src;                                   // 记住来源
		lock_open(LOCK_OPEN_MS);                            // 开锁 3 秒
		return;                                             // 返回
	}

	if (xSemaphoreTake(s_lock_mutex, pdMS_TO_TICKS(200U)) == pdTRUE)  // 抢到互斥锁再动作，最多等 200ms
	{
		s_last_src = src;                                   // 记下本次开锁来源
		snprintf(msg, sizeof(msg), "[LOCK] req src=%s\r\n", src_name(src));  // 打印是谁请求开锁
		ota_uart_send_str(msg);                             // 输出日志
		lock_open(LOCK_OPEN_MS);                            // 开锁 3 秒
		lock_beep(80U);                                     // 成功开锁提示音嘀 80ms
		xSemaphoreGive(s_lock_mutex);                       // 用完立刻还回互斥锁
	}
	else                                                    // 200ms 没抢到说明正在忙
	{
		ota_uart_send_str("[LOCK] busy\r\n");               // 打印忙提示
	}
}

void lock_selftest(void)                                    // 自检 PE0 吸合 1 秒再断开（不影响累计次数）
{
	ota_uart_send_str("[LOCK] selftest: ON 1s\r\n");        // 开始自检日志
	lock_hw_on();                                           // 打开 PE0
	vTaskDelay(pdMS_TO_TICKS(1000U));                       // 维持 1 秒
	lock_hw_off();                                          // 关掉 PE0
	ota_uart_send_str("[LOCK] selftest done\r\n");          // 结束自检日志
}

static void vLockTask(void *pvParameters)                   // 锁体看护任务：负责到点自动落锁、5 秒安全熔断与门磁监测
{
	char msg[48];                                           // 门磁变化日志缓冲
	uint32_t now;                                           // 当前 FreeRTOS 节拍
	uint8_t cur_door;                                       // 本轮读到的门磁 PC6 电平

	(void)pvParameters;                                     // 消除未使用参数警告
	s_door_state = (uint8_t)HAL_GPIO_ReadPin(DOOR_SENSOR_GPIO_Port, DOOR_SENSOR_Pin);  // 采一次开机门磁初态

	for (;;)                                                // 永不退出的看护循环
	{
		if (s_state == LOCK_STATE_OPEN)                     // 只要锁正通电开着就盯着时间
		{
			now = xTaskGetTickCount();                      // 读当前节拍
			if ((int32_t)(now - s_deadline) >= 0)           // 第一道防线：3 秒正常开锁到期自动关闭
			{
				lock_close();                               // 落锁
			}
			else if ((int32_t)(now - (s_on_tick + pdMS_TO_TICKS(LOCK_OPEN_MAX_MS))) >= 0)  // 第二道防线：5 秒硬上限强行断电防烧锁
			{
				ota_uart_send_str("[LOCK] hard limit 5s force OFF\r\n");  // 打印硬熔断报警
				lock_close();                               // 强制断电落锁
			}
		}

		cur_door = (uint8_t)HAL_GPIO_ReadPin(DOOR_SENSOR_GPIO_Port, DOOR_SENSOR_Pin);  // 读取门磁 PC6 电平
		if (cur_door != s_door_state)                       // 门的开合状态刚发生变化
		{
			s_door_state = cur_door;                        // 记下最新门磁状态供 OLED 同步展示
			snprintf(msg, sizeof(msg), "[DOOR] state=%u\r\n", (unsigned int)cur_door);  // 拼状态变化日志
			ota_uart_send_str(msg);                         // 打印到串口
		}

		vTaskDelay(pdMS_TO_TICKS(50U));                     // 每 50ms 巡检一次，响应快又不占 CPU
	}
}

void lock_start(void)                                       // 初始化锁体状态并启动高优先级看护任务
{
	s_state = LOCK_STATE_CLOSED;                            // 开机默认落锁态
	s_last_src = 0U;                                        // 尚无开锁记录
	s_open_count = 0U;                                      // 次数清零
	lock_hw(0U);                                            // 上电先把 PE0 置低确保继电器断开

	s_lock_mutex = xSemaphoreCreateMutex();                 // 创建开锁互斥锁
	xTaskCreate(vLockTask, "LOCK", 256U, NULL, 3U, NULL);   // 创建优先级 3 的看护任务（比键盘/显示高，保证按时断电）
}
