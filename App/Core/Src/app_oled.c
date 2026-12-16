#include "app_oled.h"                                       // 本模块启动声明
#include "ssd1306.h"                                        // SSD1306 显存绘制与按页刷新底层驱动
#include "ota_meta.h"                                       // OTA_SLOT_A_ADDR 判定当前跑在哪一槽
#include "lock.h"                                           // 查询锁开闭、倒计时、次数与门磁状态
#include "app_pass.h"                                       // 查询当前输入的密码明文与锁定倒计时
#include "app_fp.h"                                         // 查询 AS608 指纹在线态、命中页号、分数与总数
#include "esp8266.h"                                        // 查询 ESP-01S Wi-Fi 与 MQTT 联网状态
#include "ota_service.h"                                    // ota_uart_send_str 串口日志
#include "FreeRTOS.h"                                       // FreeRTOS 内核定义
#include "task.h"                                           // vTaskDelay / xTaskCreate
#include <stdio.h>                                          // snprintf 拼装每一行显示内容
#include <string.h>                                         // strcmp / strcpy / memset

#define OLED_LINE_NUM       5U                              // 主界面一共占用上面 5 页（页 0~4）

static I2C_HandleTypeDef *s_oled_hi2c = NULL;               // 保存 I2C1 句柄，等调度器启动后在任务里安全初始化 OLED

static const char *src_name(uint8_t src)                    // 把开锁来源编码转成界面短名字
{
	switch (src)                                            // 匹配开锁来源
	{
		case SRC_PASS: return "PASS";                       // 密码开锁
		case SRC_FP:   return "FP";                         // 指纹开锁
		case SRC_NET:  return "NET";                        // 远程开锁
		default:       return "-";                          // 未知
	}
}

static void vOledTask(void *pvParameters)                   // OLED 5 行动态刷新任务（只刷内容有变化的页）
{
	char cur[OLED_LINE_NUM][24];                            // 这一帧生成的 5 行待显示文本
	char prev[OLED_LINE_NUM][24];                           // 上一帧已经刷上屏幕的 5 行缓存，用来差分比对
	char msg[64];                                           // I2C 出错恢复提示缓冲
	uint8_t i;                                              // 行下标循环变量
	uint32_t err_last = 0U;                                 // 上次记录的 I2C 累计错次
	uint32_t err_now;                                       // 本轮查到的 I2C 累计错次

	(void)pvParameters;                                     // 消除未使用参数警告

	// 必须等调度器开启、BASEPRI 解封后再初始化 OLED，避免调度前 HAL 阻塞和延时卡死
	ssd1306_init(s_oled_hi2c);                              // 发送初始化指令并清全屏
	if (HAL_I2C_IsDeviceReady(s_oled_hi2c, SSD1306_I2C_ADDR, 3U, 100U) != HAL_OK)  // 顺手探测一次 OLED 是否在线
	{
		ota_uart_send_str("[OLED] 0x3C not found\r\n");     // 没找到给串口报个警告
	}

	for (i = 0U; i < OLED_LINE_NUM; i++)                    // 开局把历史缓存清空，保证第一帧全画出来
	{
		prev[i][0] = '\0';                                  // 置空串强制初次刷新
	}

	for (;;)                                                // 持续后台刷新
	{
		// 第 0 页：门锁名称和当前跑在 A 槽还是 B 槽
		if (SCB->VTOR == OTA_SLOT_A_ADDR)                   // 向量表基址在 A 槽
		{
			snprintf(cur[0], sizeof(cur[0]), "SmartLock2.0 [A]");  // 显示 A 槽运行标识
		}
		else                                                // 在 B 槽运行
		{
			snprintf(cur[0], sizeof(cur[0]), "SmartLock2.0 [B]");  // 显示 B 槽运行标识
		}

		// 第 1 页：开锁状态倒计时，或落锁状态下的开锁总次数加门磁实时状态
		if (lock_get_state() == LOCK_STATE_OPEN)            // 门锁正通电开着
		{
			snprintf(cur[1], sizeof(cur[1]), "OPEN %us %s",
				(unsigned int)lock_get_remain_s(),
				src_name(lock_get_last_src()));
		}
		else                                                // 正常落锁状态
		{
			snprintf(cur[1], sizeof(cur[1]), "CLOSED c:%lu D:%u",
				(unsigned long)lock_get_open_count(),
				(unsigned int)lock_get_door_state());
		}

		// 第 2 页：锁定倒计时或密码明文输入显示
		if (g_pass_locked != 0U)                            // 连错 3 次被锁住了
		{
			snprintf(cur[2], sizeof(cur[2]), "LOCKED %us", (unsigned int)g_pass_remain_s);  // 显式锁定剩余秒数
		}
		else if (g_pass_len > 0U)                           // 正在输入密码
		{
			snprintf(cur[2], sizeof(cur[2]), "PWD:%s", (const char *)g_pass_disp);  // 显示已按下的数字
		}
		else                                                // 还没开始输入
		{
			snprintf(cur[2], sizeof(cur[2]), "PWD:____");     // 提示等待输入 4 位密码
		}

		// 第 3 页：AS608 指纹模块实时状态与匹配分数
		if (g_fp_state == FP_ST_OFFLINE)                    // 指纹头未应答或掉线
		{
			snprintf(cur[3], sizeof(cur[3]), "FP:offline");  // 提示离线
		}
		else if (g_fp_state == FP_ST_ENROLL)                // 正在串口引导录入新指纹
		{
			snprintf(cur[3], sizeof(cur[3]), "FP:enroll...");  // 提示请按两次手指
		}
		else if (g_fp_state == FP_ST_MATCH)                 // 刚刚识别成功开锁
		{
			snprintf(cur[3], sizeof(cur[3]), "FP:OK #%u s:%u",
				(unsigned int)g_fp_page,
				(unsigned int)g_fp_score);
		}
		else if (g_fp_state == FP_ST_LOWSCORE)              // 匹配到但分数太低拒开
		{
			snprintf(cur[3], sizeof(cur[3]), "FP:low s:%u", (unsigned int)g_fp_score);
		}
		else if (g_fp_state == FP_ST_NOMATCH)               // 库里未匹配到这根手指
		{
			snprintf(cur[3], sizeof(cur[3]), "FP:no match");  // 提示未匹配
		}
		else                                                // 待机等待按压态
		{
			snprintf(cur[3], sizeof(cur[3]), "FP:ready (%u)", (unsigned int)g_fp_count);  // 显示就绪和已存总数
		}

		// 第 4 页：ESP-01S Wi-Fi 与 MQTT 实时联网状态
		if (g_esp_state == ESP_ST_MQTT)                     // MQTT 已连上并完成订阅
		{
			snprintf(cur[4], sizeof(cur[4]), "NET:mqtt ok");  // 显示网络全通
		}
		else if (g_esp_state == ESP_ST_WIFI)                // Wi-Fi 已连上，正在尝试连 Broker
		{
			snprintf(cur[4], sizeof(cur[4]), "NET:wifi ok");  // 显示热点已连接
		}
		else if (g_esp_state == ESP_ST_AT)                  // AT 握手已通过，正在连热点
		{
			snprintf(cur[4], sizeof(cur[4]), "NET:at ok");  // 显示模组 AT 就绪
		}
		else                                                // 模组未应答或断线等待重连
		{
			snprintf(cur[4], sizeof(cur[4]), "NET:off");    // 显示网络离线
		}

		// 逐页差分刷新：哪页文字变了才通过 I2C 写哪页，省掉无效总线占用
		for (i = 0U; i < OLED_LINE_NUM; i++)                // 遍历第 0~4 页
		{
			if (strcmp(cur[i], prev[i]) == 0)               // 这页内容和屏幕上一模一样
			{
				continue;                                   // 跳过不刷
			}

			ssd1306_fill_page(i, 0U);                       // 先把这页显存清成全黑，防上条长字符残影
			if (cur[i][0] != '\0')                          // 非空串再画上去
			{
				ssd1306_draw_string(0U, i, cur[i]);         // 从最左边第 0 列画字符串
			}
			ssd1306_refresh_page(i);                        // 只把这一页（128 字节）刷进 OLED
			strcpy(prev[i], cur[i]);                        // 更新缓存记录
		}

		// 检测 I2C 总线异常并自动自愈重刷，防拔插抖动把屏幕卡死
		err_now = ssd1306_err_count();                      // 读取累计出错次数
		if (err_now != err_last)                            // 有新增错误出现
		{
			snprintf(msg, sizeof(msg), "[OLED] i2c err total=%lu\r\n", (unsigned long)err_now);  // 报一次出错日志
			ota_uart_send_str(msg);                         // 发送日志
			err_last = err_now;                             // 同步计数
			ssd1306_bus_recover();                          // 重新复位初始化 I2C1
			ssd1306_clear();                                // 清空本地显存
			memset(prev, 0, sizeof(prev));                  // 清空旧行缓存，下轮强刷全屏
		}

		vTaskDelay(pdMS_TO_TICKS(250U));                    // 每 250ms 刷新一轮界面，兼顾响应与流畅度
	}
}

void app_oled_start(I2C_HandleTypeDef *hi2c)                // 记录 I2C 句柄并创建界面显示任务（实际初始化放到任务内）
{
	s_oled_hi2c = hi2c;                                     // 先存下句柄，不在调度器启动前碰 I2C 和延时
	xTaskCreate(vOledTask, "OLED", 384U, NULL, 1U, NULL);   // 创建优先级 1 的显示任务（384 字栈）
}
