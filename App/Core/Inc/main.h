/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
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

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32f4xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
#define KEY_C0_Pin GPIO_PIN_4
#define KEY_C0_GPIO_Port GPIOC
#define KEY_R3_Pin GPIO_PIN_0
#define KEY_R3_GPIO_Port GPIOB
#define KEY_R2_Pin GPIO_PIN_1
#define KEY_R2_GPIO_Port GPIOB
#define W25Q_CS_Pin GPIO_PIN_12
#define W25Q_CS_GPIO_Port GPIOB
#define FORCE_OTA_Pin GPIO_PIN_8
#define FORCE_OTA_GPIO_Port GPIOD
#define BEEP_Pin GPIO_PIN_9
#define BEEP_GPIO_Port GPIOD
#define DOOR_SENSOR_Pin GPIO_PIN_6
#define DOOR_SENSOR_GPIO_Port GPIOC
#define WIFI_EN_Pin GPIO_PIN_7
#define WIFI_EN_GPIO_Port GPIOC
#define FP_TOUCH_Pin GPIO_PIN_8
#define FP_TOUCH_GPIO_Port GPIOC
#define KEY_R0_Pin GPIO_PIN_11
#define KEY_R0_GPIO_Port GPIOA
#define KEY_C2_Pin GPIO_PIN_12
#define KEY_C2_GPIO_Port GPIOA
#define LED_STATUS_Pin GPIO_PIN_15
#define LED_STATUS_GPIO_Port GPIOA
#define KEY_R1_Pin GPIO_PIN_3
#define KEY_R1_GPIO_Port GPIOB
#define KEY_C3_Pin GPIO_PIN_5
#define KEY_C3_GPIO_Port GPIOB
#define KEY_C1_Pin GPIO_PIN_9
#define KEY_C1_GPIO_Port GPIOB
#define LOCK_IN_Pin GPIO_PIN_0
#define LOCK_IN_GPIO_Port GPIOE

/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
