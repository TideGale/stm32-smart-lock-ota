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
#include "ota_meta.h"
#include "w25q.h"
#include "ota_service.h"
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
// 校验 W25Q128 芯片 ID 与 0x000000 扇区 256 字节擦写读
static void w25q_selftest(void)
{
	char msg[96];
	uint8_t wr_buf[256];
	uint8_t rd_buf[256];
	uint32_t id;
	uint32_t bad = 0U;
	uint16_t i;

	id = w25q_read_jedec_id();
	snprintf(msg, sizeof(msg),
		"[W25Q] jedec_id=0x%06lX (%s)\r\n",
		(unsigned long)id,
		(id == 0xEF4018UL) ? "OK" : "FAIL");
	ota_uart_send_str(msg);

	if (id != 0xEF4018UL)
	{
		return;
	}

	for (i = 0U; i < 256U; i++)
	{
		wr_buf[i] = (uint8_t)(i ^ 0xA5U);
		rd_buf[i] = 0U;
	}

	if (w25q_sector_erase_4k(0x000000UL) != 0U)
	{
		ota_uart_send_str("[W25Q] erase timeout\r\n");
		return;
	}

	if (w25q_page_program(0x000000UL, wr_buf, 256U) != 0U)
	{
		ota_uart_send_str("[W25Q] program timeout\r\n");
		return;
	}

	w25q_read_data(0x000000UL, rd_buf, 256U);

	for (i = 0U; i < 256U; i++)
	{
		if (rd_buf[i] != wr_buf[i])
		{
			bad++;
		}
	}

	snprintf(msg, sizeof(msg),
		"[W25Q] rw_test 256B @0x000000 bad=%lu (%s)\r\n",
		(unsigned long)bad,
		(bad == 0UL) ? "PASS" : "FAIL");
	ota_uart_send_str(msg);
}

// 驱动有源蜂鸣器短响指定毫秒
static void beep_pulse(uint32_t ms)
{
	HAL_GPIO_WritePin(BEEP_GPIO_Port, BEEP_Pin, GPIO_PIN_SET);
	HAL_Delay(ms);
	HAL_GPIO_WritePin(BEEP_GPIO_Port, BEEP_Pin, GPIO_PIN_RESET);
}

// 输出开锁脉冲控制信号指定毫秒
static void lock_pulse(uint32_t ms)
{
	char msg[48];

	snprintf(msg, sizeof(msg), "[LOCK] open %lu ms\r\n", (unsigned long)ms);
	ota_uart_send_str(msg);

	HAL_GPIO_WritePin(LOCK_IN_GPIO_Port, LOCK_IN_Pin, GPIO_PIN_SET);
	HAL_Delay(ms);
	HAL_GPIO_WritePin(LOCK_IN_GPIO_Port, LOCK_IN_Pin, GPIO_PIN_RESET);

	ota_uart_send_str("[LOCK] close\r\n");
}
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */
	// 安全兜底：若从调试器直接复位进 App，按当前代码地址自动修正中断向量表基址
	if (SCB->VTOR == OTA_BOOT_ADDR)
	{
		uint32_t pc_addr = (uint32_t)main;

		if (pc_addr >= OTA_SLOT_B_ADDR)
		{
			SCB->VTOR = OTA_SLOT_B_ADDR;
		}
		else if (pc_addr >= OTA_SLOT_A_ADDR)
		{
			SCB->VTOR = OTA_SLOT_A_ADDR;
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
  /* USER CODE BEGIN 2 */
	char msg[128];
	uint32_t last_led_tick = HAL_GetTick();
	uint32_t last_log_tick = HAL_GetTick();
	uint8_t rx_ch = 0U;
	ota_meta_t meta;
	const char *slot_name;

	// 初始化串口接收中断环形缓冲，确保收到升级包时不丢字节
	ota_uart_init();

	slot_name = (SCB->VTOR == OTA_SLOT_B_ADDR) ? "B" : "A";

	// 上电打印当前运行槽位、主频和向量表地址
	snprintf(msg, sizeof(msg),
		"[F407] boot ok, slot=%s, sysclk=%lu Hz, vtor=0x%08lX\r\n",
		slot_name,
		(unsigned long)HAL_RCC_GetSysClockFreq(),
		(unsigned long)SCB->VTOR);
	ota_uart_send_str(msg);

	// 读取 OTA 元数据并在试启动阶段完成确认
	ota_meta_load(&meta);
	if (ota_meta_is_valid(&meta) != 0)
	{
		snprintf(msg, sizeof(msg),
			"[APP] meta slot=%u trial=%u cnt=%u\r\n",
			(unsigned int)meta.active_slot,
			(unsigned int)meta.trial,
			(unsigned int)meta.boot_count);
		ota_uart_send_str(msg);

		if (meta.trial == 1U)
		{
			meta.trial = 0U;
			meta.boot_count = 0U;
			if (ota_meta_save(&meta) == 0)
			{
				ota_uart_send_str("[APP] ota trial confirmed\r\n");
			}
		}
	}
	else
	{
		ota_uart_send_str("[APP] meta invalid\r\n");
	}

	// 自动验收板载 W25Q128 与有源蜂鸣器
	w25q_selftest();
	beep_pulse(120U);
	ota_uart_send_str("[TEST] cmd: W=w25q, B=beep, L=lock, M=meta, D=recv, A=apply, R=reset\r\n");
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
		uint32_t now = HAL_GetTick();

		// 从串口中断环形缓冲读取单字符命令
		if (ota_uart_getc(&rx_ch) != 0)
		{
			if ((rx_ch == 'W') || (rx_ch == 'w'))
			{
				w25q_selftest();
			}
			else if ((rx_ch == 'B') || (rx_ch == 'b'))
			{
				beep_pulse(150U);
				ota_uart_send_str("[BEEP] ok\r\n");
			}
			else if ((rx_ch == 'L') || (rx_ch == 'l'))
			{
				lock_pulse(1000U);
			}
			else if ((rx_ch == 'M') || (rx_ch == 'm'))
			{
				ota_meta_load(&meta);
				if (ota_meta_is_valid(&meta) != 0)
				{
					snprintf(msg, sizeof(msg),
						"[APP] meta slot=%u trial=%u cnt=%u crc_a=0x%08lX crc_b=0x%08lX\r\n",
						(unsigned int)meta.active_slot,
						(unsigned int)meta.trial,
						(unsigned int)meta.boot_count,
						(unsigned long)meta.crc_a,
						(unsigned long)meta.crc_b);
					ota_uart_send_str(msg);
				}
				else
				{
					ota_uart_send_str("[APP] meta invalid\r\n");
				}
			}
			else if ((rx_ch == 'D') || (rx_ch == 'd'))
			{
				ota_recv_package();
			}
			else if ((rx_ch == 'A') || (rx_ch == 'a'))
			{
				if (ota_apply() == 0)
				{
					HAL_Delay(100U);
					NVIC_SystemReset();
				}
			}
			else if ((rx_ch == 'R') || (rx_ch == 'r'))
			{
				ota_uart_send_str("[APP] system reset\r\n");
				HAL_Delay(20U);
				NVIC_SystemReset();
			}
		}

		// 每 500ms 翻转一次底板 LED2（PA15）
		if ((now - last_led_tick) >= 500U)
		{
			last_led_tick = now;
			HAL_GPIO_TogglePin(LED_STATUS_GPIO_Port, LED_STATUS_Pin);
		}

		// 每 1000ms 打印一次运行槽位、滴答计数和 PD8 引脚电平
		if ((now - last_log_tick) >= 1000U)
		{
			uint32_t force_ota = (uint32_t)HAL_GPIO_ReadPin(FORCE_OTA_GPIO_Port, FORCE_OTA_Pin);

			last_log_tick = now;
			snprintf(msg, sizeof(msg),
				"[F407-%s] tick=%lu ms, force_ota=%lu\r\n",
				slot_name,
				(unsigned long)now,
				(unsigned long)force_ota);
			ota_uart_send_str(msg);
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
