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
#include "cmsis_os.h"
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
void MX_FREERTOS_Init(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
void w25q_selftest(void)                                    // 自检 W25Q128 的 JEDEC ID 并做 0 地址 256 字节读写比对（开放给命令行任务复用）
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

static void beep_pulse(uint32_t ms)                         // 开机调度器启动前让有源蜂鸣器短响 ms 毫秒
{
	HAL_GPIO_WritePin(BEEP_GPIO_Port, BEEP_Pin, GPIO_PIN_SET);  // PD9 给高电平开启蜂鸣器
	HAL_Delay(ms);                                          // 保持响这么久
	HAL_GPIO_WritePin(BEEP_GPIO_Port, BEEP_Pin, GPIO_PIN_RESET);  // PD9 拉低关闭蜂鸣器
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
	ota_meta_t meta;                                        // 扇区 2 元数据缓存
	const char *slot_name;                                  // 当前运行槽名称（"A" 或 "B"）

	ota_uart_init();                                        // 打开 USART2 中断收包并清空环形缓冲
	periph_esp_init();                                      // 拉高 Wi-Fi 使能脚并打开 USART3 中断接收

	slot_name = (SCB->VTOR == OTA_SLOT_B_ADDR) ? "B" : "A"; // 按中断向量表基址判断自己是 A 槽还是 B 槽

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
	beep_pulse(120U);                                       // 蜂鸣器滴一声提示即将切入 FreeRTOS 多任务
	ota_uart_send_str("[TEST] cmd: F=fp N=enroll X=clrfp E=esp S=sensor W=w25q B=beep L=lock M=meta D/A=ota R=rst\r\n");  // 打印测试菜单
  /* USER CODE END 2 */

  /* Call init function for freertos objects (in cmsis_os2.c) */
  MX_FREERTOS_Init();

  /* Start scheduler */
  osKernelStart();

  /* We should never get here as control is now taken by the scheduler */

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
  * @brief  Period elapsed callback in non blocking mode
  * @note   This function is called  when TIM6 interrupt took place, inside
  * HAL_TIM_IRQHandler(). It makes a direct call to HAL_IncTick() to increment
  * a global variable "uwTick" used as application time base.
  * @param  htim : TIM handle
  * @retval None
  */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  /* USER CODE BEGIN Callback 0 */

  /* USER CODE END Callback 0 */
  if (htim->Instance == TIM6)
  {
    HAL_IncTick();
  }
  /* USER CODE BEGIN Callback 1 */

  /* USER CODE END Callback 1 */
}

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
