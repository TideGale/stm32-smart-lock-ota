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
#include "spi.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>                                          // snprintf 格式化调试输出
#include <string.h>                                         // strlen 算发送字符串长度
#include "crc32.h"                                          // crc32_flash 算槽位整槽校验
#include "ota_meta.h"                                       // 扇区 2 元数据与 A/B 分区地址定义
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
typedef void (*app_entry_t)(void);                          // 函数指针类型，用来跳去 App 复位入口
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
// 开发期设为 1：用下载器直接烧完 App 后自动登记有效槽位 CRC32；量产封版前改成 0
#define BOOT_ADOPT_ENABLE   1                               // 1=允许自动认领新烧入槽位，0=只认元数据里的官方 CRC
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
static void uart_send_str(const char *str)                  // 通过 USART2 阻塞发一串调试信息
{
	HAL_UART_Transmit(&huart2, (uint8_t *)str, (uint16_t)strlen(str), 100U);  // 最多等 100ms 发完
}

static uint8_t app_slot_has_valid_vector(uint32_t app_addr) // 检查目标槽开头两个字（主栈顶 SP 与复位入口 PC）合不合法
{
	uint32_t sp = *(volatile uint32_t *)app_addr;           // 向量表第 0 项：初始主栈指针 MSP
	uint32_t pc = *(volatile uint32_t *)(app_addr + 4U);    // 向量表第 1 项：Reset_Handler 复位入口地址

	if ((sp < 0x20000000U) || (sp > 0x20020000U))           // 主栈顶必须落在 F407 128KB SRAM（0x20000000~0x20020000）内
	{
		return 0U;                                          // 栈顶不对说明是空槽或非固件数据
	}

	if (((pc & 0x01U) == 0U) || (pc < app_addr) || (pc >= (app_addr + OTA_SLOT_SIZE)))  // Thumb 代码 bit0 必为 1 且必须落在目标槽范围内
	{
		return 0U;                                          // 入口跑偏一样判无效
	}

	return 1U;                                              // 两项都合理，认可这个槽里有程序
}

static void boot_print_info(const ota_meta_t *m)            // 打印当前扇区 2 元数据与 A/B 槽向量表状态
{
	char msg[128];                                          // 日志拼接缓冲
	uint8_t valid_a = app_slot_has_valid_vector(OTA_SLOT_A_ADDR);  // 查 A 槽向量表是否有效
	uint8_t valid_b = app_slot_has_valid_vector(OTA_SLOT_B_ADDR);  // 查 B 槽向量表是否有效

	snprintf(msg, sizeof(msg),                              // 拼元数据关键字段
		"[BOOT] meta slot=%u trial=%u cnt=%u crc_a=0x%08lX crc_b=0x%08lX\r\n",
		(unsigned int)m->active_slot,
		(unsigned int)m->trial,
		(unsigned int)m->boot_count,
		(unsigned long)m->crc_a,
		(unsigned long)m->crc_b);
	uart_send_str(msg);                                     // 打印元数据详情

	snprintf(msg, sizeof(msg),                              // 拼两槽向量检查结果
		"[BOOT] vec_a=%u vec_b=%u\r\n",
		(unsigned int)valid_a,
		(unsigned int)valid_b);
	uart_send_str(msg);                                     // 打印向量结果
}

static void jump_to_app(uint32_t app_addr)                  // 关掉 Bootloader 外设与时钟，切向量表并跳进 App
{
	uint32_t sp;                                            // App 的初始主栈指针
	uint32_t pc;                                            // App 的复位入口地址
	uint32_t i;                                             // 清空 NVIC 寄存器组下标

	if (app_slot_has_valid_vector(app_addr) == 0U)          // 跳之前再拦一道，空槽绝对不能跳过去
	{
		return;                                             // 直接返回停在 Bootloader
	}

	sp = *(volatile uint32_t *)app_addr;                    // 读出 App 向量表第 0 项 MSP
	pc = *(volatile uint32_t *)(app_addr + 4U);             // 读出 App 向量表第 1 项 Reset_Handler

	HAL_Delay(20U);                                         // 等刚才串口最后一行日志彻底送出去再拆外设

	// 先卸载用过的外设并把 RCC 切回默认 HSI，防止 App 重配 HSE+PLL 时发生硬件冲突死机
	HAL_UART_DeInit(&huart2);                               // 卸载 USART2
	HAL_SPI_DeInit(&hspi2);                                 // 卸载 SPI2
	HAL_DeInit();                                           // 复位 HAL 外设总状态
	HAL_RCC_DeInit();                                       // 关掉 PLL 退回 16MHz HSI，交给 App 自己配 168MHz

	__disable_irq();                                        // 切换向量表和栈指针期间关闭总中断防打断

	SysTick->CTRL = 0U;                                     // 关掉 SysTick 定时器（Bootloader 留下的中断会让 App 刚进门就跑飞）
	SysTick->LOAD = 0U;                                     // 清重装值
	SysTick->VAL = 0U;                                      // 清当前计数值

	for (i = 0U; i < 8U; i++)                               // 扫一遍 Cortex-M4 全部 8 组 NVIC 寄存器
	{
		NVIC->ICER[i] = 0xFFFFFFFFU;                        // 清掉所有使能过的外设中断
		NVIC->ICPR[i] = 0xFFFFFFFFU;                        // 清掉所有可能挂起的遗留中断请求
	}

	SCB->VTOR = app_addr;                                   // 把中断向量表基址重定向到目标 App 槽首地址
	__DSB();                                                // 数据同步屏障，确保 VTOR 写到位
	__ISB();                                                // 指令同步屏障，清流水线让新向量表立刻生效
	__set_MSP(sp);                                          // 把主栈指针换成 App 自己的栈顶

	__enable_irq();                                         // 一切就绪，重新开总中断
	((app_entry_t)pc)();                                    // 强转成函数指针直接跳转过去，不再回来
}

static void boot_stay_loop(const char *reason)              // Bootloader 原地等待模式（H1 强留或无可用槽时触发），支持串口命令
{
	char msg[128];                                          // 日志拼接缓冲
	uint32_t last_tick = HAL_GetTick();                     // 上次闪烁 LED2 的时间点
	uint8_t rx_ch = 0U;                                     // 串口单字节命令接收变量
	ota_meta_t meta;                                        // 执行切槽命令时临时读写元数据

	snprintf(msg, sizeof(msg), "[BOOT] stay: %s\r\n", reason);  // 打印停留在 Bootloader 的原因
	uart_send_str(msg);                                     // 发送原因日志
	uart_send_str("[BOOT] cmd: I=info, A=slotA, B=slotB, R=reset\r\n");  // 打印可用救援命令提示

	while (1)                                               // 死循环等待人工串口命令或重新上电
	{
		uint32_t now = HAL_GetTick();                       // 读当前毫秒时间戳

		if (__HAL_UART_GET_FLAG(&huart2, UART_FLAG_ORE) != RESET)  // 如果轮询期间发生了串口溢出错误
		{
			__HAL_UART_CLEAR_OREFLAG(&huart2);              // 清掉溢出标志防收不到后续指令
		}

		if (HAL_UART_Receive(&huart2, &rx_ch, 1U, 0U) == HAL_OK)  // 非阻塞尝试收 1 字节命令
		{
			if ((rx_ch == 'I') || (rx_ch == 'i'))           // I：查看元数据与两槽向量状态
			{
				ota_meta_load(&meta);                       // 读取扇区 2
				if (ota_meta_is_valid(&meta) == 0)          // 元数据没初始化或已损坏
				{
					uart_send_str("[BOOT] meta invalid\r\n");  // 打印无效提示
				}
				else                                        // 有效就完整打出来
				{
					boot_print_info(&meta);                 // 输出元数据和 vec_a/vec_b
				}
			}
			else if ((rx_ch == 'A') || (rx_ch == 'a'))      // A：强制切回 A 槽并重启
			{
				ota_meta_load(&meta);                       // 读旧元数据保留 crc 字段
				if (ota_meta_is_valid(&meta) == 0)          // 原本就坏了则先填默认值
				{
					ota_meta_set_default(&meta);            // 重置一套干净元数据
				}
				meta.active_slot = OTA_SLOT_A;              // 目标槽改成 A
				meta.trial = 0U;                            // 清试启动标记
				meta.boot_count = 0U;                       // 清重启计数
				ota_meta_save(&meta);                       // 写入扇区 2
				uart_send_str("[BOOT] set slot A, reset\r\n");  // 回显切槽动作
				HAL_Delay(20U);                             // 等串口发完
				NVIC_SystemReset();                         // 软复位从头启动
			}
			else if ((rx_ch == 'B') || (rx_ch == 'b'))      // B：强制切去 B 槽并重启
			{
				ota_meta_load(&meta);                       // 读旧元数据
				if (ota_meta_is_valid(&meta) == 0)          // 无效则先填默认
				{
					ota_meta_set_default(&meta);            // 初始化元数据
				}
				meta.active_slot = OTA_SLOT_B;              // 目标槽改成 B
				meta.trial = 0U;                            // 清试启动标记
				meta.boot_count = 0U;                       // 清重启计数
				ota_meta_save(&meta);                       // 写入扇区 2
				uart_send_str("[BOOT] set slot B, reset\r\n");  // 回显切槽动作
				HAL_Delay(20U);                             // 等串口发完
				NVIC_SystemReset();                         // 软复位从头启动
			}
			else if ((rx_ch == 'R') || (rx_ch == 'r'))      // R：直接软复位重试启动
			{
				uart_send_str("[BOOT] system reset\r\n");   // 打印复位提示
				HAL_Delay(20U);                             // 等日志吐完
				NVIC_SystemReset();                         // 软复位 MCU
			}
		}

		if ((now - last_tick) >= 150U)                      // 每 150ms 快闪一次 LED2，告诉人正停在 Bootloader 里
		{
			last_tick = now;                                // 刷新计时
			HAL_GPIO_TogglePin(LED_STATUS_GPIO_Port, LED_STATUS_Pin);  // 翻转 PA15 电平
		}
	}
}
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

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
  /* USER CODE BEGIN 2 */
	{
		char msg[128];                                      // 启动日志拼接缓冲
		ota_meta_t meta;                                    // 扇区 2 元数据副本
		uint8_t slot;                                       // 本次实际要跳转的槽位
		uint8_t other;                                      // 备胎槽位（当前槽的另一半）
		uint8_t fell_back = 0U;                             // 标记本次是否因为校验失败改走备胎槽
		uint32_t expect;                                    // 期望的目标槽 CRC32
		uint32_t crc;                                       // 现场重算出来的目标槽 CRC32
		uint8_t i;                                          // 开机闪灯循环计数

		// 上电快闪 3 下 LED2（PA15 高电平亮），肉眼确认已进入 Bootloader
		for (i = 0U; i < 3U; i++)                           // 闪 3 个来回
		{
			HAL_GPIO_WritePin(LED_STATUS_GPIO_Port, LED_STATUS_Pin, GPIO_PIN_SET);  // 点亮 LED2
			HAL_Delay(80U);                                 // 亮 80ms
			HAL_GPIO_WritePin(LED_STATUS_GPIO_Port, LED_STATUS_Pin, GPIO_PIN_RESET);  // 熄灭 LED2
			HAL_Delay(80U);                                 // 灭 80ms
		}

		snprintf(msg, sizeof(msg),                          // 打印 Bootloader 启动和当前系统主频
			"[BOOT] F407 Bootloader start, sysclk=%lu Hz\r\n",
			(unsigned long)HAL_RCC_GetSysClockFreq());
		uart_send_str(msg);                                 // 发到串口

		// 检查 H1 强制 OTA 跳线帽（PD8 内部上拉，插上跳线帽就拉低为 0）
		if (HAL_GPIO_ReadPin(FORCE_OTA_GPIO_Port, FORCE_OTA_Pin) == GPIO_PIN_RESET)  // H1 处于短接拉低状态
		{
			boot_stay_loop("H1 force OTA active");          // 死守 Bootloader 等待串口操作，不跳进 App
		}

		ota_meta_load(&meta);                               // 从扇区 2 读出元数据
		if (ota_meta_is_valid(&meta) == 0)                  // 元数据第一次上电为空或被破坏
		{
			uart_send_str("[BOOT] meta invalid, init default slot A\r\n");  // 提示正在写默认元数据
			ota_meta_set_default(&meta);                    // 填出厂默认：从 A 槽起步
			if (ota_meta_save(&meta) != 0)                  // 擦写扇区 2 保存
			{
				boot_stay_loop("meta save failed");         // 连元数据都写失败就原地停留报警
			}
		}

#if BOOT_ADOPT_ENABLE
		{
			// 开发期自动认领调试器直接烧进去的有效固件，CRC 没变时不重复擦扇区 2 省寿命
			uint32_t new_crc_a = 0U;                        // 现场扫描 A 槽算出的 CRC
			uint32_t new_crc_b = 0U;                        // 现场扫描 B 槽算出的 CRC

			if (app_slot_has_valid_vector(OTA_SLOT_A_ADDR) != 0U)  // A 槽向量表像个真程序
			{
				new_crc_a = crc32_flash(OTA_SLOT_A_ADDR, OTA_SLOT_SIZE);  // 算 A 槽整槽 CRC32
			}
			if (app_slot_has_valid_vector(OTA_SLOT_B_ADDR) != 0U)  // B 槽向量表像个真程序
			{
				new_crc_b = crc32_flash(OTA_SLOT_B_ADDR, OTA_SLOT_SIZE);  // 算 B 槽整槽 CRC32
			}

			if ((new_crc_a != meta.crc_a) || (new_crc_b != meta.crc_b))  // 只要任一槽内容和档案对不上
			{
				meta.crc_a = new_crc_a;                     // 刷新 A 槽存档 CRC
				meta.crc_b = new_crc_b;                     // 刷新 B 槽存档 CRC
				ota_meta_save(&meta);                       // 刷回扇区 2
				snprintf(msg, sizeof(msg),                  // 打印认领后的双槽 CRC 值
					"[BOOT] adopt crc_a=0x%08lX crc_b=0x%08lX\r\n",
					(unsigned long)meta.crc_a,
					(unsigned long)meta.crc_b);
				uart_send_str(msg);                         // 发送日志
			}
		}
#endif

		slot = meta.active_slot;                            // 先准备跳向元数据指定的活动槽
		other = (slot == OTA_SLOT_A) ? OTA_SLOT_B : OTA_SLOT_A;  // 记下对面那槽当备胎

		expect = (slot == OTA_SLOT_A) ? meta.crc_a : meta.crc_b;  // 拿出档案里记录的目标槽期望 CRC
		crc = (app_slot_has_valid_vector(ota_slot_addr(slot)) != 0U)  // 只要向量表合法就现场全槽算一遍 CRC32
			? crc32_flash(ota_slot_addr(slot), OTA_SLOT_SIZE)
			: 0U;

		snprintf(msg, sizeof(msg),                          // 打印验槽比对信息
			"[BOOT] check slot=%u crc=0x%08lX expect=0x%08lX\r\n",
			(unsigned int)slot,
			(unsigned long)crc,
			(unsigned long)expect);
		uart_send_str(msg);                                 // 输出检查日志

		// 如果活动槽向量坏了或 CRC 校验不匹配，赶紧去查备用槽救场
		if ((app_slot_has_valid_vector(ota_slot_addr(slot)) == 0U) ||
		    ((expect != 0U) && (crc != expect)))
		{
			uint32_t expect2 = (other == OTA_SLOT_A) ? meta.crc_a : meta.crc_b;  // 取备胎槽的档案 CRC
			uint32_t crc2 = (app_slot_has_valid_vector(ota_slot_addr(other)) != 0U)  // 现场重算备胎槽 CRC
				? crc32_flash(ota_slot_addr(other), OTA_SLOT_SIZE)
				: 0U;

			snprintf(msg, sizeof(msg),                      // 汇报活动槽失效并尝试备用槽
				"[BOOT] slot %u bad, try other=%u crc=0x%08lX expect=0x%08lX\r\n",
				(unsigned int)slot,
				(unsigned int)other,
				(unsigned long)crc2,
				(unsigned long)expect2);
			uart_send_str(msg);                             // 输出切槽日志

			if ((app_slot_has_valid_vector(ota_slot_addr(other)) != 0U) &&  // 备胎槽向量合法且 CRC 对得上（或 0 未登记）
			    ((expect2 == 0U) || (crc2 == expect2)))
			{
				slot = other;                               // 改跳备用槽
				fell_back = 1U;                             // 记下本次走了紧急回退
			}
			else                                            // 两边都不合法，真没固件可跑了
			{
				boot_stay_loop("no valid app in A or B");   // 留在 Bootloader 等着救援
			}
		}

		// 试启动防砖保护：刚 OTA 完（trial=1）如果连崩 3 次没进 App 确认，第 4 次自动回滚旧槽
		if ((meta.trial == 1U) && (fell_back == 0U))        // 正常按 trial=1 跳新槽前记账
		{
			if (meta.boot_count >= 3U)                      // 前面 3 次启动全都半路复位了，判定新固件是坏的
			{
				uint8_t old_slot = meta.active_slot;        // 记下失败的新槽编号

				meta.active_slot = other;                   // 强行切回旧的稳定槽
				meta.trial = 0U;                            // 结束试启动状态
				meta.boot_count = 0U;                       // 清零尝试次数
				ota_meta_save(&meta);                       // 永久写回扇区 2 完成回滚
				slot = meta.active_slot;                    // 本次马上就跳回旧槽
				snprintf(msg, sizeof(msg),                  // 打印自动回滚结果
					"[BOOT] trial rollback %u -> %u\r\n",
					(unsigned int)old_slot,
					(unsigned int)slot);
				uart_send_str(msg);                         // 发送回滚通知
			}
			else                                            // 还没满 3 次，先记一笔再放行试跑
			{
				meta.boot_count++;                          // 启动尝试计数加 1
				ota_meta_save(&meta);                       // 先写盘保底，万一跳过去立刻死机下次重启还能计数
				snprintf(msg, sizeof(msg),                  // 打印第几次试跑
					"[BOOT] trial boot_count=%u\r\n",
					(unsigned int)meta.boot_count);
				uart_send_str(msg);                         // 输出日志
			}
		}

		snprintf(msg, sizeof(msg),                          // 打印即将跳转的目标槽位和绝对地址
			"[BOOT] jump to slot %u (0x%08lX)\r\n",
			(unsigned int)slot,
			(unsigned long)ota_slot_addr(slot));
		uart_send_str(msg);                                 // 送出跳转前最后一条消息

		jump_to_app(ota_slot_addr(slot));                   // 一去不回地跳入目标 App
		boot_stay_loop("jump returned unexpectedly");       // 正常情况永远跑不到这里，真跑到了就停住报错
	}
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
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
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
  RCC_OscInitStruct.PLL.PLLM = 8;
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
