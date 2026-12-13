#include "app_pass.h"                                       // 本模块密码参数与全局状态导出
#include "app_key.h"                                        // xKeyQueue 按键事件队列
#include "lock.h"                                           // lock_request / lock_beep 开锁与提示音
#include "ota_service.h"                                    // ota_uart_send_str 串口日志
#include "FreeRTOS.h"                                       // FreeRTOS 内核定义
#include "task.h"                                           // xTaskGetTickCount / xTaskCreate
#include "queue.h"                                          // xQueueReceive
#include <stdio.h>                                          // snprintf 格式化日志
#include <string.h>                                         // strcmp / strncpy

volatile uint8_t g_pass_len = 0U;                           // 当前已输入密码位数（OLED 读取）
volatile char g_pass_disp[8] = "";                          // 当前已输入密码明文串（OLED 读取）
volatile uint8_t g_pass_locked = 0U;                        // 当前是否被锁死（1=锁定）
volatile uint16_t g_pass_remain_s = 0U;                     // 锁定倒计时剩余秒数

static char s_buf[PASS_BUF_MAX + 1U];                       // 本地正在拼装的密码缓冲（多留 1 字节给 '\0'）
static uint8_t s_len = 0U;                                  // 本地已输入长度
static uint8_t s_fail = 0U;                                 // 连续输错次数
static uint8_t s_locked = 0U;                               // 本地锁定标志
static uint32_t s_unlock_tick = 0U;                         // 计划自动解封的系统节拍时刻

static void pass_clear(void)                                // 清空当前已输入密码并同步给 OLED
{
	s_len = 0U;                                             // 本地长度归零
	s_buf[0] = '\0';                                        // 截断本地字符串
	g_pass_len = 0U;                                        // 全局长度归零
	g_pass_disp[0] = '\0';                                  // OLED 显示同步清空
}

static void pass_lock(uint32_t ms)                          // 连续输错超限，锁死键盘密码输入 ms 毫秒
{
	char msg[64];                                           // 串口日志拼接缓冲

	s_locked = 1U;                                          // 本地置锁定态
	s_fail = 0U;                                            // 失败计数清零，解封后重新算 3 次
	s_unlock_tick = xTaskGetTickCount() + pdMS_TO_TICKS(ms);  // 计算未来解封时刻
	g_pass_locked = 1U;                                     // 通知 OLED 切换显示 LOCKED 倒计时
	g_pass_remain_s = (uint16_t)((ms + 999U) / 1000U);      // 立刻填入初始剩余秒数

	snprintf(msg, sizeof(msg), "[PASS] fail %u/%u, locked %lus\r\n",  // 打印触发锁定的原因和时长
		(unsigned int)PASS_MAX_FAIL,
		(unsigned int)PASS_MAX_FAIL,
		(unsigned long)(ms / 1000U));
	ota_uart_send_str(msg);                                 // 发串口日志
}

static uint8_t pass_submit(void)                            // 校验当前输好的密码（正确开锁返回 1，错误记账返回 0）
{
	char msg[64];                                           // 串口日志缓冲

	if (s_len == 0U)                                        // 啥也没输直接按了确认
	{
		ota_uart_send_str("[PASS] empty\r\n");              // 提示输入为空
		return 0U;                                          // 空提交不算错密码，直接返回
	}

	if ((s_len == PASS_LEN) && (strcmp(s_buf, PASS_CODE) == 0))  // 长度和内容完全匹配预设密码
	{
		ota_uart_send_str("[PASS] ok\r\n");                 // 打印验证通过
		pass_clear();                                       // 清空输入框等待下回使用
		s_fail = 0U;                                        // 连续错误次数清零
		lock_request(SRC_PASS);                             // 走互斥开锁入口打开 PE0 三秒
		return 1U;                                          // 返回开锁成功
	}

	pass_clear();                                           // 密码错了，把错误输入全清空重输
	s_fail++;                                               // 连续错误计数加 1
	snprintf(msg, sizeof(msg), "[PASS] fail %u/%u\r\n",     // 打印当前输错次数
		(unsigned int)s_fail,
		(unsigned int)PASS_MAX_FAIL);
	ota_uart_send_str(msg);                                 // 发串口日志

	lock_beep(80U);                                         // 错密码连滴两声提示拒绝
	vTaskDelay(pdMS_TO_TICKS(80U));                         // 间隔 80ms
	lock_beep(80U);                                         // 第二声提示音

	if (s_fail >= PASS_MAX_FAIL)                            // 连错满 3 次
	{
		pass_lock(PASS_LOCK_MS);                            // 触发 30 秒密码锁定
	}

	return 0U;                                              // 返回验证失败
}

static void pass_handle_key(char key)                       // 分发处理一个有效按键（适配电脑小键盘布局）
{
	char msg[80];                                           // 串口日志拼接缓冲

	if ((key >= '0') && (key <= '9'))                       // 数字键 0~9：往缓冲区追加一位
	{
		if (s_len >= PASS_BUF_MAX)                          // 已经输满 4 位了
		{
			snprintf(msg, sizeof(msg), "[PASS] max %u digits, press +\r\n", (unsigned int)PASS_BUF_MAX);  // 提示按 + 确认
			ota_uart_send_str(msg);                         // 发送提示
			return;                                         // 不再继续追加
		}

		s_buf[s_len] = key;                                 // 写入当前字符
		s_len++;                                            // 长度加 1
		s_buf[s_len] = '\0';                                // 补上字符串结尾
		g_pass_len = s_len;                                 // 更新全局长度
		strncpy((char *)g_pass_disp, s_buf, PASS_BUF_MAX);  // 同步明文串给 OLED
		g_pass_disp[PASS_BUF_MAX] = '\0';                   // 确保结束符安全

		snprintf(msg, sizeof(msg),                          // 打印当前输入进度
			"[PASS] key=%c len=%u/%u disp=%s\r\n",
			key,
			(unsigned int)s_len,
			(unsigned int)PASS_BUF_MAX,
			(const char *)g_pass_disp);
		ota_uart_send_str(msg);                             // 发串口日志
		return;                                             // 数字键处理完毕
	}

	if (key == '-')                                         // 小键盘 '-' 键：退格删掉最后 1 位
	{
		if (s_len > 0U)                                     // 还有字符才能删
		{
			s_len--;                                        // 长度减 1
			s_buf[s_len] = '\0';                            // 截断末尾
			g_pass_len = s_len;                             // 更新全局长度
			strncpy((char *)g_pass_disp, s_buf, PASS_BUF_MAX);  // 同步给 OLED
			g_pass_disp[PASS_BUF_MAX] = '\0';               // 确保字符串结束
		}

		snprintf(msg, sizeof(msg), "[PASS] back len=%u\r\n", (unsigned int)s_len);  // 打印退格后长度
		ota_uart_send_str(msg);                             // 输出日志
		return;                                             // 退格处理完毕
	}

	if (key == 'N')                                         // 小键盘 'N'（Num Lock）键：一键清空全部已输密码
	{
		pass_clear();                                       // 清空本地与 OLED 缓冲
		ota_uart_send_str("[PASS] cleared\r\n");            // 打印清空提示
		return;                                             // 清空完毕
	}

	if (key == '+')                                         // 小键盘 '+' 键：提交密码确认开锁
	{
		pass_submit();                                      // 校验并尝试开锁
		return;                                             // 提交完毕
	}
}

static void vPassTask(void *pvParameters)                   // 密码输入状态机与锁定倒计时任务
{
	char msg[64];                                           // 锁定倒计时及启动提示缓冲
	char key;                                               // 从队列取到的按键字符
	uint32_t left_ms;                                       // 剩余锁定毫秒数
	uint32_t now;                                           // 当前 FreeRTOS 节拍

	(void)pvParameters;                                     // 消除未用参数警告
	snprintf(msg, sizeof(msg), "[PASS] start, code len=%u\r\n", (unsigned int)PASS_LEN);  // 任务就绪后再打启动日志
	ota_uart_send_str(msg);                                 // 发串口日志

	for (;;)                                                // 任务主循环
	{
		if (s_locked != 0U)                                 // 正处于锁定期内，顺手刷新剩余秒数或解封
		{
			now = xTaskGetTickCount();                      // 读当前节拍
			if ((int32_t)(now - s_unlock_tick) >= 0)        // 锁定时间终于到期了
			{
				s_locked = 0U;                              // 解封本地标志
				g_pass_locked = 0U;                         // 解封 OLED 显示状态
				g_pass_remain_s = 0U;                       // 清空剩余秒数
				ota_uart_send_str("[PASS] unlocked\r\n");   // 打印恢复正常提示
			}
			else                                            // 还没到期，继续算剩余秒数给 OLED 看
			{
				left_ms = (s_unlock_tick - now) * portTICK_PERIOD_MS;  // 算出剩余毫秒数
				g_pass_remain_s = (uint16_t)((left_ms + 999U) / 1000U);  // 向上取整成秒
			}
		}

		if (xQueueReceive(xKeyQueue, &key, pdMS_TO_TICKS(200U)) != pdTRUE)  // 等 200ms 取键，顺便定期回去刷倒计时
		{
			continue;                                       // 超时没按键就回去重查锁定倒计时
		}

		if (s_locked != 0U)                                 // 锁定期间哪怕按了正确密码也拒绝响应
		{
			snprintf(msg, sizeof(msg), "[PASS] locked, %us left\r\n", (unsigned int)g_pass_remain_s);  // 提示还剩几秒
			ota_uart_send_str(msg);                         // 发串口提示
			continue;                                       // 丢弃这次按键
		}

		pass_handle_key(key);                               // 正常状态下交给按键分发逻辑
	}
}

void app_pass_start(void)                                   // 初始化密码模块状态并拉起密码任务
{
	s_len = 0U;                                             // 输入长度清零
	s_fail = 0U;                                            // 失败次数清零
	s_locked = 0U;                                          // 初始不锁定
	s_buf[0] = '\0';                                        // 输入缓冲清空
	g_pass_len = 0U;                                        // 全局长度清零
	g_pass_disp[0] = '\0';                                  // 全局显示串清空
	g_pass_locked = 0U;                                     // 全局锁定态清零
	g_pass_remain_s = 0U;                                   // 锁定秒数清零

	xTaskCreate(vPassTask, "PASS", 320U, NULL, 2U, NULL);   // 创建优先级 2 的密码处理任务（320 字栈）
}
