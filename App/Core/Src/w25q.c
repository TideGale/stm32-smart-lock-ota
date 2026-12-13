#include "w25q.h"                                           // 本模块对外声明
#include "main.h"                                           // W25Q_CS 引脚定义
#include "spi.h"                                            // hspi2 句柄（PB13/PB14/PB15）

static void w25q_cs_low(void)                               // 拉低 W25Q128 片选（选中芯片，准备发命令）
{
	HAL_GPIO_WritePin(W25Q_CS_GPIO_Port, W25Q_CS_Pin, GPIO_PIN_RESET);  // PB12 输出低电平
}

static void w25q_cs_high(void)                              // 拉高 W25Q128 片选（结束本次 SPI 通信）
{
	HAL_GPIO_WritePin(W25Q_CS_GPIO_Port, W25Q_CS_Pin, GPIO_PIN_SET);  // PB12 输出高电平
}

static uint8_t w25q_wait_busy(uint32_t timeout_ms)          // 死等 W25Q128 内部擦写完成（0 空闲，1 超时）
{
	uint32_t start = HAL_GetTick();                         // 记下开始等的系统毫秒时间戳
	uint8_t cmd[2] = {0x05U, 0xFFU};                        // 0x05 读状态寄存器 1，后跟 1 个哑元字节
	uint8_t rx[2] = {0U, 0U};                               // 接收回传状态字节

	while ((HAL_GetTick() - start) < timeout_ms)            // 没超过最大等待时间就一直轮询
	{
		w25q_cs_low();                                      // 拉低片选开始查询
		HAL_SPI_TransmitReceive(&hspi2, cmd, rx, 2U, 50U);  // 发 0x05 同时把状态寄存器 1 读回来
		w25q_cs_high();                                     // 拉高片选结束这一轮查询

		if ((rx[1] & 0x01U) == 0U)                          // bit0（BUSY 位）变成 0 说明内部忙完了
		{
			return 0U;                                      // 擦写完成，正常返回
		}
	}

	return 1U;                                              // 超过期限还在忙，返回超时错
}

static void w25q_write_enable(void)                         // 发写使能指令（每次擦除或写入前必须发一次）
{
	uint8_t cmd = 0x06U;                                    // 0x06 是 W25Q 的 Write Enable 指令码

	w25q_cs_low();                                          // 拉低片选
	HAL_SPI_Transmit(&hspi2, &cmd, 1U, 50U);                // 发 1 字节写使能命令
	w25q_cs_high();                                         // 拉高片选生效
}

uint32_t w25q_read_jedec_id(void)                           // 读芯片身份号（正常是 0xEF4018：Winbond W25Q128）
{
	uint8_t tx[4] = {0x9FU, 0xFFU, 0xFFU, 0xFFU};           // 0x9F 读 JEDEC ID，后面凑 3 个哑元时钟
	uint8_t rx[4] = {0U, 0U, 0U, 0U};                       // rx[1..3] 装厂商、存储类型、容量三个字节

	w25q_cs_low();                                          // 拉低片选开始读取
	HAL_SPI_TransmitReceive(&hspi2, tx, rx, 4U, 100U);      // 收发 4 字节 SPI 数据
	w25q_cs_high();                                         // 拉高片选释放总线

	return ((uint32_t)rx[1] << 16) | ((uint32_t)rx[2] << 8) | (uint32_t)rx[3];  // 拼成 24 位 JEDEC ID 返回
}

uint8_t w25q_sector_erase_4k(uint32_t addr)                 // 擦掉 addr 所在的 4KB 扇区（0 成功，1 超时）
{
	uint8_t cmd[4];                                         // 1 字节命令码 + 3 字节 24 位地址

	cmd[0] = 0x20U;                                         // 0x20 是 4KB Sector Erase 命令
	cmd[1] = (uint8_t)(addr >> 16);                         // 24 位地址高字节
	cmd[2] = (uint8_t)(addr >> 8);                          // 24 位地址中字节
	cmd[3] = (uint8_t)addr;                                 // 24 位地址低字节

	w25q_write_enable();                                    // 擦除前先开写使能
	w25q_cs_low();                                          // 拉低片选
	HAL_SPI_Transmit(&hspi2, cmd, 4U, 50U);                 // 发 4 字节擦除命令和地址
	w25q_cs_high();                                         // 拉高片选触发芯片开始擦除

	return w25q_wait_busy(500U);                            // 4K 扇区擦除最多等 500ms
}

uint8_t w25q_page_program(uint32_t addr, const uint8_t *buf, uint16_t len)  // 往一页里写最多 256 字节（0 成功，1 超时）
{
	uint8_t cmd[4];                                         // 1 字节页写命令 + 3 字节地址

	cmd[0] = 0x02U;                                         // 0x02 是 Page Program 命令
	cmd[1] = (uint8_t)(addr >> 16);                         // 24 位地址高字节
	cmd[2] = (uint8_t)(addr >> 8);                          // 24 位地址中字节
	cmd[3] = (uint8_t)addr;                                 // 24 位地址低字节

	w25q_write_enable();                                    // 写入前先开写使能
	w25q_cs_low();                                          // 拉低片选
	HAL_SPI_Transmit(&hspi2, cmd, 4U, 50U);                 // 先发命令和 24 位起始地址
	HAL_SPI_Transmit(&hspi2, (uint8_t *)buf, len, 100U);    // 紧接着把整页数据送过去（不能跨页边界）
	w25q_cs_high();                                         // 拉高片选触发片内编程

	return w25q_wait_busy(100U);                            // 页编程很快，最多等 100ms
}

void w25q_read_data(uint32_t addr, uint8_t *buf, uint16_t len)  // 从 addr 起连续读 len 字节到 buf
{
	uint8_t cmd[4];                                         // 1 字节读命令 + 3 字节地址

	cmd[0] = 0x03U;                                         // 0x03 是标准 Read Data 命令
	cmd[1] = (uint8_t)(addr >> 16);                         // 24 位地址高字节
	cmd[2] = (uint8_t)(addr >> 8);                          // 24 位地址中字节
	cmd[3] = (uint8_t)addr;                                 // 24 位地址低字节

	w25q_cs_low();                                          // 拉低片选
	HAL_SPI_Transmit(&hspi2, cmd, 4U, 50U);                 // 先送命令和读地址
	HAL_SPI_Receive(&hspi2, buf, len, 100U);                // 连续读出 len 字节数据
	w25q_cs_high();                                         // 拉高片选结束读取
}
