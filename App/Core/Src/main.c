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
// 通过 USART2 阻塞发送调试字符串
static void uart_send_str(const char *str)
{
	HAL_UART_Transmit(&huart2, (uint8_t *)str, (uint16_t)strlen(str), 100U);
}

// 拉低 W25Q128 片选
static void w25q_cs_low(void)
{
	HAL_GPIO_WritePin(W25Q_CS_GPIO_Port, W25Q_CS_Pin, GPIO_PIN_RESET);
}

// 拉高 W25Q128 片选
static void w25q_cs_high(void)
{
	HAL_GPIO_WritePin(W25Q_CS_GPIO_Port, W25Q_CS_Pin, GPIO_PIN_SET);
}

// 读取 W25Q128 JEDEC ID，正常为 0xEF4018
static uint32_t w25q_read_jedec_id(void)
{
	uint8_t tx[4] = {0x9FU, 0xFFU, 0xFFU, 0xFFU};
	uint8_t rx[4] = {0U, 0U, 0U, 0U};

	w25q_cs_low();
	HAL_SPI_TransmitReceive(&hspi2, tx, rx, 4U, 100U);
	w25q_cs_high();

	return ((uint32_t)rx[1] << 16) | ((uint32_t)rx[2] << 8) | (uint32_t)rx[3];
}

// 等待 W25Q128 内部擦写完成，超时返回 1
static uint8_t w25q_wait_busy(uint32_t timeout_ms)
{
	uint32_t start = HAL_GetTick();
	uint8_t cmd[2] = {0x05U, 0xFFU};
	uint8_t rx[2] = {0U, 0U};

	while ((HAL_GetTick() - start) < timeout_ms)
	{
		w25q_cs_low();
		HAL_SPI_TransmitReceive(&hspi2, cmd, rx, 2U, 50U);
		w25q_cs_high();

		if ((rx[1] & 0x01U) == 0U)
		{
			return 0U;
		}
	}
	return 1U;
}

// 发送写使能命令
static void w25q_write_enable(void)
{
	uint8_t cmd = 0x06U;

	w25q_cs_low();
	HAL_SPI_Transmit(&hspi2, &cmd, 1U, 50U);
	w25q_cs_high();
}

// 擦除指定地址所在的 4KB 扇区
static uint8_t w25q_sector_erase_4k(uint32_t addr)
{
	uint8_t cmd[4];

	cmd[0] = 0x20U;
	cmd[1] = (uint8_t)(addr >> 16);
	cmd[2] = (uint8_t)(addr >> 8);
	cmd[3] = (uint8_t)addr;

	w25q_write_enable();
	w25q_cs_low();
	HAL_SPI_Transmit(&hspi2, cmd, 4U, 50U);
	w25q_cs_high();

	return w25q_wait_busy(500U);
}

// 按页写入不超过 256 字节数据
static uint8_t w25q_page_program(uint32_t addr, const uint8_t *buf, uint16_t len)
{
	uint8_t cmd[4];

	cmd[0] = 0x02U;
	cmd[1] = (uint8_t)(addr >> 16);
	cmd[2] = (uint8_t)(addr >> 8);
	cmd[3] = (uint8_t)addr;

	w25q_write_enable();
	w25q_cs_low();
	HAL_SPI_Transmit(&hspi2, cmd, 4U, 50U);
	HAL_SPI_Transmit(&hspi2, (uint8_t *)buf, len, 100U);
	w25q_cs_high();

	return w25q_wait_busy(100U);
}

// 从指定地址连续读取数据
static void w25q_read_data(uint32_t addr, uint8_t *buf, uint16_t len)
{
	uint8_t cmd[4];

	cmd[0] = 0x03U;
	cmd[1] = (uint8_t)(addr >> 16);
	cmd[2] = (uint8_t)(addr >> 8);
	cmd[3] = (uint8_t)addr;

	w25q_cs_low();
	HAL_SPI_Transmit(&hspi2, cmd, 4U, 50U);
	HAL_SPI_Receive(&hspi2, buf, len, 100U);
	w25q_cs_high();
}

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
	uart_send_str(msg);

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
		uart_send_str("[W25Q] erase timeout\r\n");
		return;
	}

	if (w25q_page_program(0x000000UL, wr_buf, 256U) != 0U)
	{
		uart_send_str("[W25Q] program timeout\r\n");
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
	uart_send_str(msg);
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
	uart_send_str(msg);

	HAL_GPIO_WritePin(LOCK_IN_GPIO_Port, LOCK_IN_Pin, GPIO_PIN_SET);
	HAL_Delay(ms);
	HAL_GPIO_WritePin(LOCK_IN_GPIO_Port, LOCK_IN_Pin, GPIO_PIN_RESET);

	uart_send_str("[LOCK] close\r\n");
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

	// 上电打印主频和向量表地址
	snprintf(msg, sizeof(msg),
		"[F407] boot ok, sysclk=%lu Hz, vtor=0x%08lX\r\n",
		(unsigned long)HAL_RCC_GetSysClockFreq(),
		(unsigned long)SCB->VTOR);
	uart_send_str(msg);

	// 读取 OTA 元数据并在试启动阶段完成确认
	ota_meta_load(&meta);
	if (ota_meta_is_valid(&meta) != 0)
	{
		snprintf(msg, sizeof(msg),
			"[APP] meta slot=%u trial=%u cnt=%u\r\n",
			(unsigned int)meta.active_slot,
			(unsigned int)meta.trial,
			(unsigned int)meta.boot_count);
		uart_send_str(msg);

		if (meta.trial == 1U)
		{
			meta.trial = 0U;
			meta.boot_count = 0U;
			if (ota_meta_save(&meta) == 0)
			{
				uart_send_str("[APP] ota trial confirmed\r\n");
			}
		}
	}
	else
	{
		uart_send_str("[APP] meta invalid\r\n");
	}

	// 自动验收板载 W25Q128 与有源蜂鸣器
	w25q_selftest();
	beep_pulse(120U);
	uart_send_str("[TEST] cmd: W=w25q, B=beep, L=lock(1s), M=meta, R=reset\r\n");
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
		uint32_t now = HAL_GetTick();

		// 清除串口溢出标志，防止连续收字节后阻塞接收
		if (__HAL_UART_GET_FLAG(&huart2, UART_FLAG_ORE) != RESET)
		{
			__HAL_UART_CLEAR_OREFLAG(&huart2);
		}

		// 非阻塞轮询串口单字符命令
		if (HAL_UART_Receive(&huart2, &rx_ch, 1U, 0U) == HAL_OK)
		{
			if ((rx_ch == 'W') || (rx_ch == 'w'))
			{
				w25q_selftest();
			}
			else if ((rx_ch == 'B') || (rx_ch == 'b'))
			{
				beep_pulse(150U);
				uart_send_str("[BEEP] ok\r\n");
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
					uart_send_str(msg);
				}
				else
				{
					uart_send_str("[APP] meta invalid\r\n");
				}
			}
			else if ((rx_ch == 'R') || (rx_ch == 'r'))
			{
				uart_send_str("[APP] system reset\r\n");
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

		// 每 1000ms 打印一次滴答计数和 PD8 强制 OTA 引脚电平
		if ((now - last_log_tick) >= 1000U)
		{
			uint32_t force_ota = (uint32_t)HAL_GPIO_ReadPin(FORCE_OTA_GPIO_Port, FORCE_OTA_Pin);

			last_log_tick = now;
			snprintf(msg, sizeof(msg),
				"[F407] tick=%lu ms, force_ota=%lu\r\n",
				(unsigned long)now,
				(unsigned long)force_ota);
			uart_send_str(msg);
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
