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
#include <stdio.h>
#include <string.h>
#include "crc32.h"
#include "ota_meta.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
typedef void (*app_entry_t)(void);
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
// 开发期设为 1，用调试器烧完 App 后自动登记有效槽位 CRC32；量产前改 0
#define BOOT_ADOPT_ENABLE  1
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
// 通过 USART2 阻塞发送调试字符串
static void uart_send_str(const char *str)
{
	HAL_UART_Transmit(&huart2, (uint8_t *)str, (uint16_t)strlen(str), 100U);
}

// 检查指定槽位的中断向量表前两项（MSP 栈顶与 Reset_Handler）是否合法
static uint8_t app_slot_has_valid_vector(uint32_t app_addr)
{
	uint32_t sp = *(volatile uint32_t *)app_addr;
	uint32_t pc = *(volatile uint32_t *)(app_addr + 4U);

	// 主栈顶必须落在 F407 128KB SRAM 区间（0x20000000 ~ 0x20020000）
	if ((sp < 0x20000000U) || (sp > 0x20020000U))
	{
		return 0U;
	}

	// Thumb 复位入口 bit0 为 1，且位于目标槽 Flash 范围内
	if (((pc & 0x01U) == 0U) || (pc < app_addr) || (pc >= (app_addr + OTA_SLOT_SIZE)))
	{
		return 0U;
	}

	return 1U;
}

// 打印当前元数据与 A/B 槽向量合法性
static void boot_print_info(const ota_meta_t *m)
{
	char msg[128];
	uint8_t valid_a = app_slot_has_valid_vector(OTA_SLOT_A_ADDR);
	uint8_t valid_b = app_slot_has_valid_vector(OTA_SLOT_B_ADDR);

	snprintf(msg, sizeof(msg),
		"[BOOT] meta slot=%u trial=%u cnt=%u crc_a=0x%08lX crc_b=0x%08lX\r\n",
		(unsigned int)m->active_slot,
		(unsigned int)m->trial,
		(unsigned int)m->boot_count,
		(unsigned long)m->crc_a,
		(unsigned long)m->crc_b);
	uart_send_str(msg);

	snprintf(msg, sizeof(msg),
		"[BOOT] vec_a=%u vec_b=%u\r\n",
		(unsigned int)valid_a,
		(unsigned int)valid_b);
	uart_send_str(msg);
}

// 反初始化外设、切回 HSI 并跳转到目标 App 槽位
static void jump_to_app(uint32_t app_addr)
{
	uint32_t sp;
	uint32_t pc;
	uint32_t i;

	if (app_slot_has_valid_vector(app_addr) == 0U)
	{
		return;
	}

	sp = *(volatile uint32_t *)app_addr;
	pc = *(volatile uint32_t *)(app_addr + 4U);

	// 等待最后一段串口日志发送完成
	HAL_Delay(20U);

	// 停掉外设与 PLL 时钟，防止 App 重配 HSE PLL 时冲突失败
	HAL_UART_DeInit(&huart2);
	HAL_SPI_DeInit(&hspi2);
	HAL_DeInit();
	HAL_RCC_DeInit();

	__disable_irq();

	// 关闭 SysTick 并清零，避免旧节拍中断打断跳转
	SysTick->CTRL = 0U;
	SysTick->LOAD = 0U;
	SysTick->VAL = 0U;

	// 清空所有 NVIC 使能与挂起标志
	for (i = 0U; i < 8U; i++)
	{
		NVIC->ICER[i] = 0xFFFFFFFFU;
		NVIC->ICPR[i] = 0xFFFFFFFFU;
	}

	// 重定向中断向量表并切换主栈指针
	SCB->VTOR = app_addr;
	__DSB();
	__ISB();
	__set_MSP(sp);

	__enable_irq();
	((app_entry_t)pc)();
}

// Bootloader 停留处理循环（用于 H1 强制拦截或无可用固件），支持串口调试命令
static void boot_stay_loop(const char *reason)
{
	char msg[128];
	uint32_t last_tick = HAL_GetTick();
	uint8_t rx_ch = 0U;
	ota_meta_t meta;

	snprintf(msg, sizeof(msg), "[BOOT] stay: %s\r\n", reason);
	uart_send_str(msg);
	uart_send_str("[BOOT] cmd: I=info, A=slotA, B=slotB, R=reset\r\n");

	while (1)
	{
		uint32_t now = HAL_GetTick();

		if (__HAL_UART_GET_FLAG(&huart2, UART_FLAG_ORE) != RESET)
		{
			__HAL_UART_CLEAR_OREFLAG(&huart2);
		}

		if (HAL_UART_Receive(&huart2, &rx_ch, 1U, 0U) == HAL_OK)
		{
			if ((rx_ch == 'I') || (rx_ch == 'i'))
			{
				ota_meta_load(&meta);
				if (ota_meta_is_valid(&meta) == 0)
				{
					uart_send_str("[BOOT] meta invalid\r\n");
				}
				else
				{
					boot_print_info(&meta);
				}
			}
			else if ((rx_ch == 'A') || (rx_ch == 'a'))
			{
				ota_meta_load(&meta);
				if (ota_meta_is_valid(&meta) == 0)
				{
					ota_meta_set_default(&meta);
				}
				meta.active_slot = OTA_SLOT_A;
				meta.trial = 0U;
				meta.boot_count = 0U;
				ota_meta_save(&meta);
				uart_send_str("[BOOT] set slot A, reset\r\n");
				HAL_Delay(20U);
				NVIC_SystemReset();
			}
			else if ((rx_ch == 'B') || (rx_ch == 'b'))
			{
				ota_meta_load(&meta);
				if (ota_meta_is_valid(&meta) == 0)
				{
					ota_meta_set_default(&meta);
				}
				meta.active_slot = OTA_SLOT_B;
				meta.trial = 0U;
				meta.boot_count = 0U;
				ota_meta_save(&meta);
				uart_send_str("[BOOT] set slot B, reset\r\n");
				HAL_Delay(20U);
				NVIC_SystemReset();
			}
			else if ((rx_ch == 'R') || (rx_ch == 'r'))
			{
				uart_send_str("[BOOT] system reset\r\n");
				HAL_Delay(20U);
				NVIC_SystemReset();
			}
		}

		if ((now - last_tick) >= 150U)
		{
			last_tick = now;
			HAL_GPIO_TogglePin(LED_STATUS_GPIO_Port, LED_STATUS_Pin);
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
		char msg[128];
		ota_meta_t meta;
		uint8_t slot;
		uint8_t other;
		uint8_t fell_back = 0U;
		uint32_t expect;
		uint32_t crc;
		uint8_t i;

		// 快闪三下 LED2（PA15 高电平点亮），标识已进入 Bootloader
		for (i = 0U; i < 3U; i++)
		{
			HAL_GPIO_WritePin(LED_STATUS_GPIO_Port, LED_STATUS_Pin, GPIO_PIN_SET);
			HAL_Delay(80U);
			HAL_GPIO_WritePin(LED_STATUS_GPIO_Port, LED_STATUS_Pin, GPIO_PIN_RESET);
			HAL_Delay(80U);
		}

		snprintf(msg, sizeof(msg),
			"[BOOT] F407 Bootloader start, sysclk=%lu Hz\r\n",
			(unsigned long)HAL_RCC_GetSysClockFreq());
		uart_send_str(msg);

		// 检测 H1 跳线帽（PD8 拉低）触发强制停留等待 OTA
		if (HAL_GPIO_ReadPin(FORCE_OTA_GPIO_Port, FORCE_OTA_Pin) == GPIO_PIN_RESET)
		{
			boot_stay_loop("H1 force OTA active");
		}

		// 加载扇区 2 元数据，首次上电无效则写默认配置（启动 A 槽）
		ota_meta_load(&meta);
		if (ota_meta_is_valid(&meta) == 0)
		{
			uart_send_str("[BOOT] meta invalid, init default slot A\r\n");
			ota_meta_set_default(&meta);
			if (ota_meta_save(&meta) != 0)
			{
				boot_stay_loop("meta save failed");
			}
		}

#if BOOT_ADOPT_ENABLE
		{
			// 开发期自动计算有效槽位的 CRC32，仅当变化时才擦写扇区 2
			uint32_t new_crc_a = 0U;
			uint32_t new_crc_b = 0U;

			if (app_slot_has_valid_vector(OTA_SLOT_A_ADDR) != 0U)
			{
				new_crc_a = crc32_flash(OTA_SLOT_A_ADDR, OTA_SLOT_SIZE);
			}
			if (app_slot_has_valid_vector(OTA_SLOT_B_ADDR) != 0U)
			{
				new_crc_b = crc32_flash(OTA_SLOT_B_ADDR, OTA_SLOT_SIZE);
			}

			if ((new_crc_a != meta.crc_a) || (new_crc_b != meta.crc_b))
			{
				meta.crc_a = new_crc_a;
				meta.crc_b = new_crc_b;
				ota_meta_save(&meta);
				snprintf(msg, sizeof(msg),
					"[BOOT] adopt crc_a=0x%08lX crc_b=0x%08lX\r\n",
					(unsigned long)meta.crc_a,
					(unsigned long)meta.crc_b);
				uart_send_str(msg);
			}
		}
#endif

		slot = meta.active_slot;
		other = (slot == OTA_SLOT_A) ? OTA_SLOT_B : OTA_SLOT_A;

		expect = (slot == OTA_SLOT_A) ? meta.crc_a : meta.crc_b;
		crc = (app_slot_has_valid_vector(ota_slot_addr(slot)) != 0U)
			? crc32_flash(ota_slot_addr(slot), OTA_SLOT_SIZE)
			: 0U;

		snprintf(msg, sizeof(msg),
			"[BOOT] check slot=%u crc=0x%08lX expect=0x%08lX\r\n",
			(unsigned int)slot,
			(unsigned long)crc,
			(unsigned long)expect);
		uart_send_str(msg);

		// 当前目标槽无有效向量或 CRC 校验不匹配时尝试回退到备用槽
		if ((app_slot_has_valid_vector(ota_slot_addr(slot)) == 0U) ||
		    ((expect != 0U) && (crc != expect)))
		{
			uint32_t expect2 = (other == OTA_SLOT_A) ? meta.crc_a : meta.crc_b;
			uint32_t crc2 = (app_slot_has_valid_vector(ota_slot_addr(other)) != 0U)
				? crc32_flash(ota_slot_addr(other), OTA_SLOT_SIZE)
				: 0U;

			snprintf(msg, sizeof(msg),
				"[BOOT] slot %u bad, try other=%u crc=0x%08lX expect=0x%08lX\r\n",
				(unsigned int)slot,
				(unsigned int)other,
				(unsigned long)crc2,
				(unsigned long)expect2);
			uart_send_str(msg);

			if ((app_slot_has_valid_vector(ota_slot_addr(other)) != 0U) &&
			    ((expect2 == 0U) || (crc2 == expect2)))
			{
				slot = other;
				fell_back = 1U;
			}
			else
			{
				boot_stay_loop("no valid app in A or B");
			}
		}

		// 试启动阶段统计连续启动次数，达到 3 次仍未由 App 确认则回滚切槽
		if ((meta.trial == 1U) && (fell_back == 0U))
		{
			if (meta.boot_count >= 3U)
			{
				uint8_t old_slot = meta.active_slot;

				meta.active_slot = other;
				meta.trial = 0U;
				meta.boot_count = 0U;
				ota_meta_save(&meta);
				slot = meta.active_slot;
				snprintf(msg, sizeof(msg),
					"[BOOT] trial rollback %u -> %u\r\n",
					(unsigned int)old_slot,
					(unsigned int)slot);
				uart_send_str(msg);
			}
			else
			{
				meta.boot_count++;
				ota_meta_save(&meta);
				snprintf(msg, sizeof(msg),
					"[BOOT] trial boot_count=%u\r\n",
					(unsigned int)meta.boot_count);
				uart_send_str(msg);
			}
		}

		snprintf(msg, sizeof(msg),
			"[BOOT] jump to slot %u (0x%08lX)\r\n",
			(unsigned int)slot,
			(unsigned long)ota_slot_addr(slot));
		uart_send_str(msg);

		jump_to_app(ota_slot_addr(slot));
		boot_stay_loop("jump returned unexpectedly");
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
