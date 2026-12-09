#include "w25q.h"
#include "main.h"
#include "spi.h"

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

// 读取 W25Q128 JEDEC ID，正常为 0xEF4018
uint32_t w25q_read_jedec_id(void)
{
	uint8_t tx[4] = {0x9FU, 0xFFU, 0xFFU, 0xFFU};
	uint8_t rx[4] = {0U, 0U, 0U, 0U};

	w25q_cs_low();
	HAL_SPI_TransmitReceive(&hspi2, tx, rx, 4U, 100U);
	w25q_cs_high();

	return ((uint32_t)rx[1] << 16) | ((uint32_t)rx[2] << 8) | (uint32_t)rx[3];
}

// 擦除指定地址所在的 4KB 扇区
uint8_t w25q_sector_erase_4k(uint32_t addr)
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
uint8_t w25q_page_program(uint32_t addr, const uint8_t *buf, uint16_t len)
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
void w25q_read_data(uint32_t addr, uint8_t *buf, uint16_t len)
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
