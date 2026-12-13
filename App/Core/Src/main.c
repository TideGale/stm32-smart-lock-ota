/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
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
#include "main.h"
#include "i2c.h"
#include "spi.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>                                          // snprintf 格式化串口打印
#include <string.h>                                         // 字符串长度与内存操作
#include "ota_meta.h"                                       // 扇区 2 元数据与 A/B 槽地址定义
#include "w25q.h"                                           // 板载 W25Q128 擦写读测试
#include "ota_service.h"                                    // 串口接收与 OTA 升级流程接口
#include "periph_test.h"                                    // OLED、矩阵键盘、指纹、ESP-01S、传感器验收函数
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

/* USER CODE BEGIN PV */

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
static void w25q_selftest(void)                             // 自检 W25Q128 的 JEDEC ID 并做 0 地址 256 字节读写比对
{
	char msg[96];                                           // 串口日志拼接区
	uint8_t wr_buf[256];                                    // 待写入的测试样本数据
	uint8_t rd_buf[256];                                    // 回读比对缓冲区
	uint32_t id;                                            // 读回来的 24 位 JEDEC ID
	uint32_t bad = 0U;                                      // 记录有几个字节对不上
	uint16_t i;                                             // 256 字节填充与比对下标

	id = w25q_read_jedec_id();                              // 读取芯片身份号（正常是 0xEF4018）
	snprintf(msg, sizeof(msg),                              // 拼出芯片 ID 检查结果
		"[W25Q] jedec_id=0x%06lX (%s)\r\n",
		(unsigned long)id,
		(id == 0xEF4018UL) ? "OK" : "FAIL");
	ota_uart_send_str(msg);                                 // 打印芯片 ID 结果

	if (id != 0xEF4018UL)                                   // 连芯片 ID 都读不对就别往下擦写了
	{
		return;                                             // 直接退出自检
	}

	for (i = 0U; i < 256U; i++)                             // 造一套带异或规律的测试数据，避免全 0 或全 FF 蒙混过关
	{
		wr_buf[i] = (uint8_t)(i ^ 0xA5U);                   // 写入缓冲按规律赋值
		rd_buf[i] = 0U;                                     // 读出缓冲先清零
	}

	if (w25q_sector_erase_4k(0x000000UL) != 0U)             // 擦掉 0x000000 所在的 4KB 扇区
	{
		ota_uart_send_str("[W25Q] erase timeout\r\n");      // 擦除超时报错
		return;                                             // 退出自检
	}

	if (w25q_page_program(0x000000UL, wr_buf, 256U) != 0U)  // 把 256 字节测试数据写进第 0 页
	{
		ota_uart_send_str("[W25Q] program timeout\r\n");    // 页编程超时报错
		return;                                             // 退出自检
	}

	w25q_read_data(0x000000UL, rd_buf, 256U);               // 从第 0 页原样读回来

	for (i = 0U; i < 256U; i++)                             // 逐个字节比对写入和读出的内容
	{
		if (rd_buf[i] != wr_buf[i])                         // 有差异就记一笔坏字节
		{
			bad++;                                          // 错误计数加 1
		}
	}

	snprintf(msg, sizeof(msg),                              // 汇总输出读写验收结果
		"[W25Q] rw_test 256B @0x000000 bad=%lu (%s)\r\n",
		(unsigned long)bad,
		(bad == 0UL) ? "PASS" : "FAIL");
	ota_uart_send_str(msg);                                 // 打印 PASS 或 FAIL
}

static void beep_pulse(uint32_t ms)                         // 让有源蜂鸣器短响 ms 毫秒
{
	HAL_GPIO_WritePin(BEEP_GPIO_Port, BEEP_Pin, GPIO_PIN_SET);  // PD9 给高电平开启蜂鸣器
	HAL_Delay(ms);                                          // 保持响这么久
	HAL_GPIO_WritePin(BEEP_GPIO_Port, BEEP_Pin, GPIO_PIN_RESET);  // PD9 拉低关闭蜂鸣器
}

static void lock_pulse(uint32_t ms)                         // 给继电器输出 ms 毫秒开锁脉冲
{
	char msg[48];                                           // 串口日志缓冲

	snprintf(msg, sizeof(msg), "[LOCK] open %lu ms\r\n", (unsigned long)ms);  // 打印即将开门日志
	ota_uart_send_str(msg);                                 // 发送日志

	HAL_GPIO_WritePin(LOCK_IN_GPIO_Port, LOCK_IN_Pin, GPIO_PIN_SET);  // 控制脚输出高电平吸合继电器
	HAL_Delay(ms);                                          // 保持开锁动作 ms 毫秒
	HAL_GPIO_WritePin(LOCK_IN_GPIO_Port, LOCK_IN_Pin, GPIO_PIN_RESET);  // 拉低释放继电器关锁

	ota_uart_send_str("[LOCK] close\r\n");                  // 打印关锁完毕
}
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */
	// 安全兜底：万一用调试器直接复位起跑 App（绕过了 Bootloader），按当前代码位置自动修正 VTOR
	if ((SCB->VTOR == OTA_BOOT_ADDR) || (SCB->VTOR == 0U))  // VTOR 停在 0 或 0x08000000 说明不是 Bootloader 跳过来的
	{
		uint32_t pc_addr = (uint32_t)main;                  // 看一下 main 函数自己身在片内 Flash 哪一块

		if (pc_addr >= OTA_SLOT_B_ADDR)                     // 代码地址落在 B 槽
		{
			SCB->VTOR = OTA_SLOT_B_ADDR;                    // 把中断向量表指到 B 槽起始地址
		}
		else if (pc_addr >= OTA_SLOT_A_ADDR)                // 代码地址落在 A 槽
		{
			SCB->VTOR = OTA_SLOT_A_ADDR;                    // 把中断向量表指到 A 槽起始地址
		}
	}
  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_SPI2_Init();
  MX_USART2_UART_Init();
  MX_I2C1_Init();
  MX_UART4_Init();
  MX_USART3_UART_Init();
  /* USER CODE BEGIN 2 */
	char msg[128];                                          // 串口输出缓冲
	uint32_t last_led_tick = HAL_GetTick();                 // 上次闪烁 LED2 的时间
	uint32_t last_force_ota = (uint32_t)HAL_GPIO_ReadPin(FORCE_OTA_GPIO_Port, FORCE_OTA_Pin);  // 记住 PD8 上回电平，跳变时能第一时间发现
	uint8_t rx_ch = 0U;                                     // 串口单字节指令接收变量
	ota_meta_t meta;                                        // 扇区 2 元数据缓存
	const char *slot_name;                                  // 当前运行槽名称（"A" 或 "B"）
	uint8_t last_door;                                      // 记住门磁 PC6 上次状态，变化时马上打印
	uint8_t last_touch;                                     // 记住指纹触摸 PC8 上次状态，变化时马上打印
	uint8_t kr = 0U;                                        // 键盘扫出来的行坐标（0~3）
	uint8_t kc = 0U;                                        // 键盘扫出来的列坐标（0~3）
	char key_ch;                                            // 本轮键盘轮询吐出的有效键字符

	ota_uart_init();                                        // 打开 USART2 中断收包并清空环形缓冲
	periph_esp_init();                                      // 拉高 Wi-Fi 使能脚并打开 USART3 中断接收

	slot_name = (SCB->VTOR == OTA_SLOT_B_ADDR) ? "B" : "A"; // 按中断向量表基址判断自己是 A 槽还是 B 槽
	last_door = (uint8_t)HAL_GPIO_ReadPin(DOOR_SENSOR_GPIO_Port, DOOR_SENSOR_Pin);  // 采一次开机时的门磁初态
	last_touch = (uint8_t)HAL_GPIO_ReadPin(FP_TOUCH_GPIO_Port, FP_TOUCH_Pin);  // 采一次开机时的指纹触摸初态

	snprintf(msg, sizeof(msg),                              // 开机报告：当前槽位、168MHz 主频与 VTOR 地址
		"[F407] boot ok, slot=%s, sysclk=%lu Hz, vtor=0x%08lX\r\n",
		slot_name,
		(unsigned long)HAL_RCC_GetSysClockFreq(),
		(unsigned long)SCB->VTOR);
	ota_uart_send_str(msg);                                 // 发到调试串口

	ota_meta_load(&meta);                                   // 读取扇区 2 元数据看看是不是正在试启动
	if (ota_meta_is_valid(&meta) != 0)                      // 元数据合法
	{
		snprintf(msg, sizeof(msg),                          // 打印当前元数据状态
			"[APP] meta slot=%u trial=%u cnt=%u\r\n",
			(unsigned int)meta.active_slot,
			(unsigned int)meta.trial,
			(unsigned int)meta.boot_count);
		ota_uart_send_str(msg);                             // 输出状态

		if (meta.trial == 1U)                               // 说明刚升级完新槽第一次跑通到这里
		{
			meta.trial = 0U;                                // 清掉试启动标记，表示新固件转正成功
			meta.boot_count = 0U;                           // 失败尝试次数归零
			if (ota_meta_save(&meta) == 0)                  // 刷回扇区 2 落盘确认
			{
				ota_uart_send_str("[APP] ota trial confirmed\r\n");  // 打印升级转正提示
			}
		}
	}
	else                                                    // 元数据异常（正常有 Bootloader 不会走到这）
	{
		ota_uart_send_str("[APP] meta invalid\r\n");        // 打印报警提示
	}

	w25q_selftest();                                        // 开机自动验收板载 W25Q128 读写
	periph_oled_test();                                     // 开机顺便点亮 I2C1 OLED 并画棋盘格边框
	beep_pulse(120U);                                       // 蜂鸣器滴一声提示系统就绪
	ota_uart_send_str("[TEST] cmd: O=oled F=fp E=esp S=sensor W=w25q B=beep L=lock M=meta D/A=ota R=rst\r\n");  // 打印外设与 OTA 调试菜单
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
		uint32_t now = HAL_GetTick();                       // 读系统当前毫秒节拍
		uint8_t cur_door;                                   // 本轮读到的门磁实时电平
		uint8_t cur_touch;                                  // 本轮读到的指纹触摸实时电平

		if (ota_uart_getc(&rx_ch) != 0)                     // 轮询环形缓冲看有没有串口控制指令进来
		{
			if ((rx_ch == 'O') || (rx_ch == 'o'))           // O：手动复测 I2C1 OLED 屏幕
			{
				periph_oled_test();                         // 探测 0x3C 并重刷棋盘格图
			}
			else if ((rx_ch == 'F') || (rx_ch == 'f'))      // F：测试 UART4 AS608 指纹头握手
			{
				periph_as608_test();                        // 发默认密码握手包并打印应答
			}
			else if ((rx_ch == 'E') || (rx_ch == 'e'))      // E：测试 USART3 ESP-01S Wi-Fi 模组
			{
				periph_esp_test();                          // 发 AT 与 AT+GMR 并打印回显
			}
			else if ((rx_ch == 'S') || (rx_ch == 's'))      // S：查看各开关量传感器和使能脚电平
			{
				periph_print_sensors();                     // 打印 PC6/PC8/PD8/PC7 实时状态
			}
			else if ((rx_ch == 'W') || (rx_ch == 'w'))      // W：手动复测板载 W25Q128
			{
				w25q_selftest();                            // 跑一遍芯片 ID 和 256B 读写比对
			}
			else if ((rx_ch == 'B') || (rx_ch == 'b'))      // B：测试蜂鸣器响 150ms
			{
				beep_pulse(150U);                           // 鸣叫一下
				ota_uart_send_str("[BEEP] ok\r\n");         // 回显完成
			}
			else if ((rx_ch == 'L') || (rx_ch == 'l'))      // L：测试输出 1 秒开锁脉冲
			{
				lock_pulse(1000U);                          // 驱动开锁脚 1000ms
			}
			else if ((rx_ch == 'M') || (rx_ch == 'm'))      // M：读取并打印扇区 2 元数据全字段
			{
				ota_meta_load(&meta);                       // 读扇区 2
				if (ota_meta_is_valid(&meta) != 0)          // 元数据校验通过
				{
					snprintf(msg, sizeof(msg),              // 拼元数据各字段内容
						"[APP] meta slot=%u trial=%u cnt=%u crc_a=0x%08lX crc_b=0x%08lX\r\n",
						(unsigned int)meta.active_slot,
						(unsigned int)meta.trial,
						(unsigned int)meta.boot_count,
						(unsigned long)meta.crc_a,
						(unsigned long)meta.crc_b);
					ota_uart_send_str(msg);                 // 打印元数据
				}
				else                                        // 元数据失效
				{
					ota_uart_send_str("[APP] meta invalid\r\n");  // 打印失效提示
				}
			}
			else if ((rx_ch == 'D') || (rx_ch == 'd'))      // D：进入 OTA 串口收包模式，存进 W25Q128
			{
				ota_recv_package();                         // 擦暂存区并收 .bin 升级包
			}
			else if ((rx_ch == 'A') || (rx_ch == 'a'))      // A：校验 W25Q128 暂存区并刷入非活动槽，随后重启
			{
				if (ota_apply() == 0)                       // 搬运、回读和改元数据全都成功
				{
					HAL_Delay(100U);                        // 等结束日志吐完
					NVIC_SystemReset();                     // 软复位由 Bootloader 跳去新槽试运行
				}
			}
			else if ((rx_ch == 'R') || (rx_ch == 'r'))      // R：软件复位 MCU
			{
				ota_uart_send_str("[APP] system reset\r\n");  // 打印复位提示
				HAL_Delay(20U);                             // 等串口发完
				NVIC_SystemReset();                         // 复位芯片
			}
		}

		key_ch = periph_keypad_poll(&kr, &kc);              // 非阻塞扫一次 4x4 键盘，按稳了吐出键字符
		if (key_ch != 0)                                    // 有有效按键触发了按下边沿
		{
			snprintf(msg, sizeof(msg),                      // 打印行列坐标（0~3）和键值，方便现场核对线序
				"[KEY] r=%u c=%u key='%c'\r\n",
				(unsigned int)kr,
				(unsigned int)kc,
				key_ch);
			ota_uart_send_str(msg);                         // 发送按键日志
			beep_pulse(30U);                                // 蜂鸣器短滴 30ms 给按键反馈音
		}

		cur_door = (uint8_t)HAL_GPIO_ReadPin(DOOR_SENSOR_GPIO_Port, DOOR_SENSOR_Pin);  // 读取门磁 PC6 当前状态
		if (cur_door != last_door)                          // 磁铁靠近或离开导致电平跳变了
		{
			last_door = cur_door;                           // 更新记忆状态
			snprintf(msg, sizeof(msg), "[DOOR] state=%u\r\n", (unsigned int)cur_door);  // 拼出边沿变化通知
			ota_uart_send_str(msg);                         // 立刻打印到串口
		}

		cur_touch = (uint8_t)HAL_GPIO_ReadPin(FP_TOUCH_GPIO_Port, FP_TOUCH_Pin);  // 读取指纹触摸唤醒脚 PC8 当前状态
		if (cur_touch != last_touch)                        // 手指摸上去或拿开导致电平变化了
		{
			last_touch = cur_touch;                         // 更新记忆状态
			snprintf(msg, sizeof(msg), "[FP] touch=%u\r\n", (unsigned int)cur_touch);  // 拼出触摸变化日志
			ota_uart_send_str(msg);                         // 立刻打印到串口
		}

		if ((now - last_led_tick) >= 500U)                  // 每隔 500ms 闪一下状态灯（PA15）表示主循环活着
		{
			last_led_tick = now;                            // 刷新闪烁时刻
			HAL_GPIO_TogglePin(LED_STATUS_GPIO_Port, LED_STATUS_Pin);  // 翻转 PA15 输出电平
		}

		// 仅在 PD8 电平跳变时即时报一次，平时保持串口安静方便测外设
		{
			uint32_t force_ota = (uint32_t)HAL_GPIO_ReadPin(FORCE_OTA_GPIO_Port, FORCE_OTA_Pin);  // 读 PD8 强制 OTA 脚（1=未插，0=插了跳线帽）

			if (force_ota != last_force_ota)                // PD8 拔插跳线帽导致电平刚变过
			{
				last_force_ota = force_ota;                 // 刷新记忆状态
				snprintf(msg, sizeof(msg),                  // 拼出即时跳变日志
					"[F407-%s] force_ota=%lu (t=%lu ms)\r\n",
					slot_name,
					(unsigned long)force_ota,
					(unsigned long)now);
				ota_uart_send_str(msg);                     // 立刻输出
			}
		}
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 4;
  RCC_OscInitStruct.PLL.PLLN = 168;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 4;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
