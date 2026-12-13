#include "app_fp.h"                                         // 本模块状态宏、导出变量与接口声明
#include "as608.h"                                          // AS608 指纹头底层协议函数
#include "lock.h"                                           // lock_request / lock_beep 开锁与提示音
#include "ota_service.h"                                    // ota_uart_send_str 串口日志
#include "FreeRTOS.h"                                       // FreeRTOS 内核定义
#include "task.h"                                           // vTaskDelay / xTaskGetTickCount / xTaskCreate
#include <stdio.h>                                          // snprintf 拼装串口日志

#define FP_RESULT_HOLD_MS   2000U                           // 识别结果在 OLED 上停留 2 秒后恢复待机提示
#define FP_RELEASE_WAIT_MS  1500U                           // 识别完最多等 1.5 秒抬手，防一直按着连触发

volatile uint8_t g_fp_state = FP_ST_OFFLINE;                // 开机默认离线，握手成功切为待机
volatile uint16_t g_fp_score = 0U;                          // 最近一次匹配分数
volatile uint16_t g_fp_page = 0U;                           // 最近一次匹配页号
volatile uint16_t g_fp_count = 0U;                          // 当前模块指纹模板总数

static volatile uint8_t s_req_info = 0U;                    // 串口 F 命令请求标志（仅在指纹任务里消费）
static volatile uint8_t s_req_enroll = 0U;                  // 串口 N 命令请求录入标志
static volatile uint8_t s_req_clear = 0U;                   // 串口 X 命令请求清库标志

static void fp_wait_touch_release(void)                     // 等触摸唤醒脚回低电平，防止一次按压触发好几回识别
{
	uint32_t elapsed = 0U;                                  // 已等待毫秒数

	while (HAL_GPIO_ReadPin(FP_TOUCH_GPIO_Port, FP_TOUCH_Pin) == GPIO_PIN_SET)  // 只要手指还压在传感器上
	{
		if (elapsed >= FP_RELEASE_WAIT_MS)                  // 超过 1.5 秒还没抬手就不再死等
		{
			break;                                          // 退出等待
		}
		vTaskDelay(pdMS_TO_TICKS(50U));                     // 让出 50ms
		elapsed += 50U;                                     // 累计已等时长
	}
}

static void vFpTask(void *pvParameters)                     // AS608 指纹后台任务（包揽串口指令与触摸触发识别）
{
	uint16_t page = 0U;                                     // 搜到的指纹模板页号
	uint16_t score = 0U;                                    // 本次比对匹配得分
	uint16_t cnt = 0U;                                      // 指纹库内模板总数量
	uint16_t target_page;                                   // 录入新指纹时分配的目标页号
	uint8_t st;                                             // AS608 返回确认码
	uint8_t fail = 0U;                                      // 连续通信超时次数
	uint32_t result_tick = 0U;                              // 上一次出结果时的节拍时刻
	uint32_t touch;                                         // 实时读取的 PC8 触摸电平
	char msg[96];                                           // 串口日志拼接缓冲

	(void)pvParameters;                                     // 消除未使用参数警告

	for (;;)                                                // 外层重连循环：模块离线或掉线后每 2 秒自动重连
	{
		st = as608_init();                                  // 默认密码握手测试 UART4 通信
		if (st != AS608_OK)                                 // 没连上指纹头
		{
			g_fp_state = FP_ST_OFFLINE;                     // 通知 OLED 显示离线
			if (s_req_info != 0U)                           // 若刚好有人发 F 查状态，顺带回一句离线
			{
				s_req_info = 0U;                            // 清掉请求
				ota_uart_send_str("[FP] offline\r\n");      // 报离线提示
			}
			vTaskDelay(pdMS_TO_TICKS(2000U));               // 隔 2 秒再重连，不占总线
			continue;                                       // 回到外层继续握手
		}

		if (as608_count(&cnt) == AS608_OK)                  // 上线顺便读取库内已存指纹数量
		{
			g_fp_count = cnt;                               // 更新全局模板总数
		}
		g_fp_state = FP_ST_IDLE;                            // 切到待机等待手指态
		snprintf(msg, sizeof(msg), "[FP] online, count=%u\r\n", (unsigned int)g_fp_count);
		ota_uart_send_str(msg);                             // 打印上线信息与已有数量

		fail = 0U;                                          // 连续失联次数清零
		for (;;)                                            // 内层业务轮询循环（每 50ms 跑一轮）
		{
			// 1. 处理 F 命令：复核在线与指纹数量
			if (s_req_info != 0U)                           // 收到串口状态查询请求
			{
				s_req_info = 0U;                            // 清掉请求标志
				if ((as608_init() == AS608_OK) && (as608_count(&cnt) == AS608_OK))  // 现场握手并查库数量
				{
					g_fp_count = cnt;                       // 刷新全局总数
					touch = (uint32_t)HAL_GPIO_ReadPin(FP_TOUCH_GPIO_Port, FP_TOUCH_Pin);  // 顺手读触摸脚电平
					snprintf(msg, sizeof(msg), "[FP] online count=%u touch=%lu\r\n",
						(unsigned int)g_fp_count, (unsigned long)touch);
					ota_uart_send_str(msg);                 // 打印实时查询结果
				}
				else                                        // 握手失败说明掉线了
				{
					g_fp_state = FP_ST_OFFLINE;             // 切为离线态
					ota_uart_send_str("[FP] offline\r\n");  // 报离线
					break;                                  // 跳出内层回外层重连
				}
			}

			// 2. 处理 N 命令：录入一枚新指纹
			if (s_req_enroll != 0U)                         // 收到串口录入新指纹请求
			{
				s_req_enroll = 0U;                          // 清掉请求标志
				g_fp_state = FP_ST_ENROLL;                  // 通知 OLED 第 3 行切为录入提示

				cnt = g_fp_count;                           // 先用缓存总数估算
				if (as608_count(&cnt) == AS608_OK)          // 能现场查到准确数量最好
				{
					g_fp_count = cnt;                       // 更新缓存总数
				}
				target_page = (uint16_t)(cnt + 1U);         // 顺序往下一格存（从第 1 页开始）
				if (target_page >= 300U)                    // 超过常用页范围则回绕到 1
				{
					target_page = 1U;                       // 回绕页号 1
				}

				snprintf(msg, sizeof(msg), "[FP] enroll start page=%u\r\n", (unsigned int)target_page);
				ota_uart_send_str(msg);                     // 打印开始录入页号
				st = as608_enroll(target_page);             // 阻塞引导按两次同一手指并存库
				if (st == AS608_OK)                         // 录入成功
				{
					if (as608_count(&cnt) == AS608_OK)      // 重读最新模板数
					{
						g_fp_count = cnt;                   // 刷新 OLED 括号里的数量
					}
					lock_beep(120U);                        // 蜂鸣器滴一声提示录成功
					snprintf(msg, sizeof(msg), "[FP] enroll ok page=%u count=%u\r\n",
						(unsigned int)target_page, (unsigned int)g_fp_count);
					ota_uart_send_str(msg);                 // 打印录入成功
				}
				else                                        // 录入超时或两次不一致
				{
					lock_beep(80U);                         // 短嘀一声提示录入没成
					snprintf(msg, sizeof(msg), "[FP] enroll fail=0x%02X\r\n", (unsigned int)st);
					ota_uart_send_str(msg);                 // 打印失败码
				}

				g_fp_state = FP_ST_IDLE;                    // 不管成败都恢复待机提示
				fp_wait_touch_release();                    // 等手松开再恢复触摸检测
			}

			// 3. 处理 X 命令：清空模块指纹库
			if (s_req_clear != 0U)                          // 收到串口清库请求
			{
				s_req_clear = 0U;                           // 清掉请求标志
				st = as608_empty();                         // 下发整库清空指令
				if (st == AS608_OK)                         // 清空成功
				{
					g_fp_count = 0U;                        // 库数量归零
					lock_beep(120U);                        // 鸣叫确认
					ota_uart_send_str("[FP] clear ok\r\n"); // 打印清库成功
				}
				else                                        // 清库失败
				{
					snprintf(msg, sizeof(msg), "[FP] clear fail=0x%02X\r\n", (unsigned int)st);
					ota_uart_send_str(msg);                 // 打印错误码
				}
				g_fp_state = FP_ST_IDLE;                    // 保持待机态
			}

			// 4. 上一次识别提示（成功/低分/不匹配）展示满 2 秒自动回待机
			if ((g_fp_state == FP_ST_MATCH) ||
				(g_fp_state == FP_ST_NOMATCH) ||
				(g_fp_state == FP_ST_LOWSCORE))
			{
				if ((xTaskGetTickCount() - result_tick) >= pdMS_TO_TICKS(FP_RESULT_HOLD_MS))
				{
					g_fp_state = FP_ST_IDLE;                // 超 2 秒切回 ready 计数展示
				}
			}

			// 5. 检测到 PC8 触摸脚变高，才发一次搜库指令（平时不狂刷光学头蓝灯）
			if (HAL_GPIO_ReadPin(FP_TOUCH_GPIO_Port, FP_TOUCH_Pin) == GPIO_PIN_SET)
			{
				st = as608_search(&page, &score);           // 拍照提特征并搜库
				if (st == AS608_OK)                         // 搜到了最接近的模板
				{
					g_fp_page = page;                       // 记录页号
					g_fp_score = score;                     // 记录匹配分数
					fail = 0U;                              // 通信正常清错误计数

					if (score >= FP_MIN_SCORE)              // 分数够高，放行开锁
					{
						g_fp_state = FP_ST_MATCH;           // 更新状态供 OLED 展示页号与分数
						result_tick = xTaskGetTickCount();  // 记下开始展示时刻
						snprintf(msg, sizeof(msg), "[FP] match page=%u score=%u\r\n",
							(unsigned int)page, (unsigned int)score);
						ota_uart_send_str(msg);             // 打印命中页号和分数
						lock_request(SRC_FP);               // 走互斥开锁入口打开 PE0 3 秒
					}
					else                                    // 勉强匹配但低于安全阈值，拒绝
					{
						g_fp_state = FP_ST_LOWSCORE;        // 更新低分拒绝状态
						result_tick = xTaskGetTickCount();  // 记下开始展示时刻
						snprintf(msg, sizeof(msg), "[FP] low score=%u (<%u), reject\r\n",
							(unsigned int)score, (unsigned int)FP_MIN_SCORE);
						ota_uart_send_str(msg);             // 打印拒开原因
						lock_beep(80U);                     // 短嘀一声提醒按正重试
					}

					fp_wait_touch_release();                // 等手指抬离再允许下一次识别
				}
				else if ((st == AS608_NO_MATCH) || (st == AS608_NOT_FOUND))  // 未收录或完全不匹配
				{
					fail = 0U;                              // 通信正常清错误计数
					g_fp_state = FP_ST_NOMATCH;             // 更新为库中无匹配状态
					result_tick = xTaskGetTickCount();      // 记下开始展示时刻
					ota_uart_send_str("[FP] no match\r\n"); // 打印未匹配日志
					lock_beep(80U);                         // 短嘀一声提示认证失败
					fp_wait_touch_release();                // 等抬手后再测下一次
				}
				else if (st == AS608_ERR_COMM)              // 串口没应答或超时
				{
					fail++;                                 // 连续超时计数加 1
					if (fail >= 5U)                         // 连着 5 次超时判定模块掉线
					{
						g_fp_state = FP_ST_OFFLINE;         // 置离线状态
						ota_uart_send_str("[FP] lost module\r\n");  // 打印掉线警告
						break;                              // 跳出内层回去每 2 秒自动重连
					}
				}
				else                                        // 例如按偏还没采到图等非致命码
				{
					fail = 0U;                              // 通信是通的，清掉失联计数
				}
			}

			vTaskDelay(pdMS_TO_TICKS(50U));                 // 每 50ms 巡检一次串口命令和 PC8 触摸电平
		}
	}
}

void app_fp_start(void)                                     // 清零状态并拉起指纹识别与管理任务
{
	g_fp_state = FP_ST_OFFLINE;                             // 启动初期等待握手结果
	g_fp_score = 0U;                                        // 分数清零
	g_fp_page = 0U;                                         // 页号清零
	g_fp_count = 0U;                                        // 总数清零
	s_req_info = 0U;                                        // 请求标志清零
	s_req_enroll = 0U;                                      // 请求标志清零
	s_req_clear = 0U;                                       // 请求标志清零

	xTaskCreate(vFpTask, "FP", 384U, NULL, 2U, NULL);       // 创建优先级 2 的指纹任务（384 字栈）
}

void app_fp_req_info(void)                                  // 供串口命令触发：查一次指纹模块在线状态与个数
{
	s_req_info = 1U;                                        // 置请求标记交由指纹任务执行 UART4 通信
}

void app_fp_req_enroll(void)                                // 供串口命令触发：录一枚新指纹
{
	s_req_enroll = 1U;                                      // 置请求标记交由指纹任务执行录入流程
}

void app_fp_req_clear(void)                                 // 供串口命令触发：清空指纹库
{
	s_req_clear = 1U;                                       // 置请求标记交由指纹任务执行整库清空
}
