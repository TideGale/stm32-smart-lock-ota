/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * File Name          : freertos.c
  * Description        : Code for freertos applications
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "FreeRTOS.h"
#include "task.h"
#include "main.h"
#include "cmsis_os.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>                                          // snprintf 拼装串口回显日志
#include "i2c.h"                                            // hi2c1 句柄传给 OLED 显示任务
#include "ota_meta.h"                                       // 扇区 2 元数据读写与分区定义
#include "w25q.h"                                           // W25Q128 片外存储接口
#include "ota_service.h"                                    // 串口命令收发与 OTA 升级流程
#include "periph_test.h"                                    // 指纹、ESP-01S 与开关传感器测试接口
#include "lock.h"                                           // PE0 锁体状态机、互斥开锁与蜂鸣器
#include "app_key.h"                                        // 4x4 键盘扫描任务与按键队列
#include "app_pass.h"                                       // 密码验证与 3 次错误锁定任务
#include "app_oled.h"                                       // OLED 5 行动态刷新任务
#include "app_fp.h"                                         // AS608 指纹监控、录入与清库任务
#include "esp8266.h"                                        // ESP-01S Wi-Fi 与 MQTT 远程控制任务
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
/* USER CODE BEGIN Variables */

/* USER CODE END Variables */
osThreadId defaultTaskHandle;

/* Private function prototypes -----------------------------------------------*/
/* USER CODE BEGIN FunctionPrototypes */
extern void w25q_selftest(void);                            // 引用 main.c 中的 W25Q128 擦写校验函数
static void vCmdTask(void *pvParameters);                   // 串口命令行与 OTA 触发处理任务原型
/* USER CODE END FunctionPrototypes */

void StartDefaultTask(void const * argument);

void MX_FREERTOS_Init(void); /* (MISRA C 2004 rule 8.1) */

/* GetIdleTaskMemory prototype (linked to static allocation support) */
void vApplicationGetIdleTaskMemory( StaticTask_t **ppxIdleTaskTCBBuffer, StackType_t **ppxIdleTaskStackBuffer, uint32_t *pulIdleTaskStackSize );

/* USER CODE BEGIN GET_IDLE_TASK_MEMORY */
static StaticTask_t xIdleTaskTCBBuffer;
static StackType_t xIdleStack[configMINIMAL_STACK_SIZE];

void vApplicationGetIdleTaskMemory( StaticTask_t **ppxIdleTaskTCBBuffer, StackType_t **ppxIdleTaskStackBuffer, uint32_t *pulIdleTaskStackSize )
{
  *ppxIdleTaskTCBBuffer = &xIdleTaskTCBBuffer;
  *ppxIdleTaskStackBuffer = &xIdleStack[0];
  *pulIdleTaskStackSize = configMINIMAL_STACK_SIZE;
  /* place for user code */
}
/* USER CODE END GET_IDLE_TASK_MEMORY */

/**
  * @brief  FreeRTOS initialization
  * @param  None
  * @retval None
  */
void MX_FREERTOS_Init(void) {
  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* USER CODE BEGIN RTOS_MUTEX */
  /* add mutexes, ... */
  /* USER CODE END RTOS_MUTEX */

  /* USER CODE BEGIN RTOS_SEMAPHORES */
  /* add semaphores, ... */
  /* USER CODE END RTOS_SEMAPHORES */

  /* USER CODE BEGIN RTOS_TIMERS */
  /* start timers, add new ones, ... */
  /* USER CODE END RTOS_TIMERS */

  /* USER CODE BEGIN RTOS_QUEUES */
  /* add queues, ... */
  /* USER CODE END RTOS_QUEUES */

  /* Create the thread(s) */
  /* definition and creation of defaultTask */
  osThreadDef(defaultTask, StartDefaultTask, osPriorityNormal, 0, 128);
  defaultTaskHandle = osThreadCreate(osThread(defaultTask), NULL);

  /* USER CODE BEGIN RTOS_THREADS */
	lock_start();                                           // 拉起高优先级锁体看护与门磁监测任务
	app_key_start();                                        // 创建按键队列并拉起 4x4 键盘扫描任务
	app_pass_start();                                       // 拉起密码输入与 3 次错误锁定任务
	app_oled_start(&hi2c1);                                 // 初始化 SSD1306 并拉起 5 行界面刷新任务
	app_fp_start();                                         // 拉起 AS608 指纹触摸识别与管理任务
	esp_start();                                            // 拉起 ESP-01S 联网、MQTT 收发与保活任务
	xTaskCreate(vCmdTask, "CMD", 512U, NULL, 1U, NULL);     // 拉起独立 2KB 栈串口命令/OTA 任务（避开默认任务 128 字小栈）
  /* USER CODE END RTOS_THREADS */

}

/* USER CODE BEGIN Header_StartDefaultTask */
/**
  * @brief  Function implementing the defaultTask thread.
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartDefaultTask */
void StartDefaultTask(void const * argument)
{
  /* USER CODE BEGIN StartDefaultTask */
	(void)argument;                                         // 消除未用参数警告

	for (;;)                                                // 默认任务只负责 LED2 心跳灯（128 字小栈足够）
	{
		HAL_GPIO_TogglePin(LED_STATUS_GPIO_Port, LED_STATUS_Pin);  // 每 500ms 翻转一次 PA15，表明 RTOS 调度活着
		osDelay(500U);                                      // 阻塞出让 CPU 500ms
	}
  /* USER CODE END StartDefaultTask */
}

/* Private application code --------------------------------------------------*/
/* USER CODE BEGIN Application */
static void vCmdTask(void *pvParameters)                    // 串口测试命令行与 PD8 跳线监测任务
{
	char msg[128];                                          // 日志拼接缓冲
	uint8_t rx_ch = 0U;                                     // 串口接收单字符指令
	uint32_t last_force_ota;                                // 记住 PD8 上次电平，跳变时立刻报警
	uint32_t force_ota;                                     // 本轮读到的 PD8 实时电平
	ota_meta_t meta;                                        // 扇区 2 元数据读取副本
	const char *slot_name;                                  // 当前运行槽名称（"A" 或 "B"）

	(void)pvParameters;                                     // 消除未用参数警告
	slot_name = (SCB->VTOR == OTA_SLOT_B_ADDR) ? "B" : "A"; // 按中断向量表基址认出自己在 A 槽还是 B 槽
	last_force_ota = (uint32_t)HAL_GPIO_ReadPin(FORCE_OTA_GPIO_Port, FORCE_OTA_Pin);  // 采一次 PD8 初态

	for (;;)                                                // 持续后台处理串口指令与强制升级脚监测
	{
		if (ota_uart_getc(&rx_ch) != 0)                     // 从调试串口环形缓冲取指令字符
		{
			if ((rx_ch == 'F') || (rx_ch == 'f'))           // F：交由指纹任务查询 AS608 在线状态与模板数
			{
				app_fp_req_info();                          // 异步发请求，避免跨任务抢占 UART4
			}
			else if ((rx_ch == 'N') || (rx_ch == 'n'))      // N：触发录入一枚新指纹
			{
				app_fp_req_enroll();                        // 由指纹任务按序分配页号并引导录入
			}
			else if ((rx_ch == 'X') || (rx_ch == 'x'))      // X：清空 AS608 指纹库
			{
				app_fp_req_clear();                         // 由指纹任务下发整库清空指令
			}
			else if ((rx_ch == 'E') || (rx_ch == 'e'))      // E：异步查询 ESP-01S 当前联网与 MQTT Broker 状态
			{
				esp_req_status();                           // 交给联网任务打印，避免抢占 USART3
			}
			else if ((rx_ch == 'S') || (rx_ch == 's'))      // S：打印门磁、触摸、PD8 与 Wi-Fi 使能脚状态
			{
				periph_print_sensors();                     // 输出各数字开关量当前电平
			}
			else if ((rx_ch == 'W') || (rx_ch == 'w'))      // W：复测板载 W25Q128 读写校验
			{
				w25q_selftest();                            // 跑一遍芯片 ID 和 256B 擦写比对
			}
			else if ((rx_ch == 'B') || (rx_ch == 'b'))      // B：测试蜂鸣器响 150ms
			{
				lock_beep(150U);                            // 用不卡系统的 FreeRTOS 延时鸣叫
				ota_uart_send_str("[BEEP] ok\r\n");         // 打印完成提示
			}
			else if ((rx_ch == 'L') || (rx_ch == 'l'))      // L：模拟远程开锁请求（PE0 开 3 秒自动关）
			{
				lock_request(SRC_NET);                      // 走统一互斥开锁入口，OLED 同步倒计时
			}
			else if ((rx_ch == 'M') || (rx_ch == 'm'))      // M：读取并打印扇区 2 元数据全部字段
			{
				ota_meta_load(&meta);                       // 读扇区 2
				if (ota_meta_is_valid(&meta) != 0)          // 元数据有效
				{
					snprintf(msg, sizeof(msg),              // 拼出槽号、试启动、失败次数与双槽 CRC
						"[APP] meta slot=%u trial=%u cnt=%u crc_a=0x%08lX crc_b=0x%08lX\r\n",
						(unsigned int)meta.active_slot,
						(unsigned int)meta.trial,
						(unsigned int)meta.boot_count,
						(unsigned long)meta.crc_a,
						(unsigned long)meta.crc_b);
					ota_uart_send_str(msg);                 // 发串口日志
				}
				else                                        // 元数据失效
				{
					ota_uart_send_str("[APP] meta invalid\r\n");  // 打印失效提示
				}
			}
			else if ((rx_ch == 'D') || (rx_ch == 'd'))      // D：进入 OTA 串口收包模式，写入 W25Q128
			{
				ota_recv_package();                         // 擦暂存区并流式收包
			}
			else if ((rx_ch == 'A') || (rx_ch == 'a'))      // A：校验暂存区并搬运到非活动槽，随后重启
			{
				if (ota_apply() == 0)                       // 搬运、回读和改元数据全部成功
				{
					vTaskDelay(pdMS_TO_TICKS(100U));        // 等最后一行日志发完
					NVIC_SystemReset();                     // 软复位交由 Bootloader 跳去新槽
				}
			}
			else if ((rx_ch == 'R') || (rx_ch == 'r'))      // R：软件复位 MCU
			{
				ota_uart_send_str("[APP] system reset\r\n");  // 打印复位通知
				vTaskDelay(pdMS_TO_TICKS(20U));             // 等日志发完
				NVIC_SystemReset();                         // 执行复位
			}
		}

		force_ota = (uint32_t)HAL_GPIO_ReadPin(FORCE_OTA_GPIO_Port, FORCE_OTA_Pin);  // 巡检 PD8 强制升级跳线电平
		if (force_ota != last_force_ota)                    // 仅在电平发生跳变时即时打印一次
		{
			last_force_ota = force_ota;                     // 更新记忆状态
			snprintf(msg, sizeof(msg),                      // 拼跳变通知
				"[F407-%s] force_ota=%lu (t=%lu ms)\r\n",
				slot_name,
				(unsigned long)force_ota,
				(unsigned long)(xTaskGetTickCount() * portTICK_PERIOD_MS));
			ota_uart_send_str(msg);                         // 输出通知
		}

		vTaskDelay(pdMS_TO_TICKS(20U));                     // 每 20ms 轮询一次串口指令，平时让出 CPU
	}
}
/* USER CODE END Application */
