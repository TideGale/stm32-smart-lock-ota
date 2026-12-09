#include "ota_service.h"
#include "main.h"
#include "usart.h"
#include "w25q.h"
#include "crc32.h"
#include "ota_meta.h"
#include <stdio.h>
#include <string.h>

#define OTA_CHUNK          256U
#define OTA_W25Q_SECTOR    4096U
#define OTA_RX_BUF_SIZE    2048U
#define OTA_RECV_IDLE_MS   3000U

static uint8_t s_rx_buf[OTA_RX_BUF_SIZE];
static volatile uint16_t s_rx_head = 0U;
static volatile uint16_t s_rx_tail = 0U;
static volatile uint32_t s_rx_drop = 0U;
static uint8_t s_rx_byte = 0U;
static uint8_t s_blk_buf[OTA_CHUNK];

// 阻塞发送调试字符串到 USART2
void ota_uart_send_str(const char *str)
{
	HAL_UART_Transmit(&huart2, (uint8_t *)str, (uint16_t)strlen(str), 100U);
}

// 启动 USART2 中断接收
void ota_uart_init(void)
{
	s_rx_head = 0U;
	s_rx_tail = 0U;
	s_rx_drop = 0U;

	HAL_NVIC_SetPriority(USART2_IRQn, 5U, 0U);
	HAL_NVIC_EnableIRQ(USART2_IRQn);
	HAL_UART_Receive_IT(&huart2, &s_rx_byte, 1U);
}

// 从环形缓冲取 1 字节，有数据返回 1
int ota_uart_getc(uint8_t *ch)
{
	if (s_rx_tail == s_rx_head)
	{
		return 0;
	}

	*ch = s_rx_buf[s_rx_tail];
	s_rx_tail = (uint16_t)((s_rx_tail + 1U) % OTA_RX_BUF_SIZE);
	return 1;
}

// HAL 串口接收完成回调：将字节入队并重启单字节中断接收
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
	if (huart->Instance == USART2)
	{
		uint16_t next = (uint16_t)((s_rx_head + 1U) % OTA_RX_BUF_SIZE);

		if (next != s_rx_tail)
		{
			s_rx_buf[s_rx_head] = s_rx_byte;
			s_rx_head = next;
		}
		else
		{
			s_rx_drop++;
		}

		HAL_UART_Receive_IT(&huart2, &s_rx_byte, 1U);
	}
}

// HAL 串口错误回调：清除溢出/帧/噪声标志后恢复中断接收
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
	if (huart->Instance == USART2)
	{
		__HAL_UART_CLEAR_OREFLAG(huart);
		__HAL_UART_CLEAR_FEFLAG(huart);
		__HAL_UART_CLEAR_NEFLAG(huart);
		HAL_UART_Receive_IT(&huart2, &s_rx_byte, 1U);
	}
}

// 判断当前运行的固件处于 A 槽还是 B 槽
static uint8_t ota_running_slot(void)
{
	return (SCB->VTOR == OTA_SLOT_A_ADDR) ? OTA_SLOT_A : OTA_SLOT_B;
}

// 通过串口流式接收固件并写入 W25Q128 暂存区
int ota_recv_package(void)
{
	char msg[128];
	uint32_t off;
	uint16_t n = 0U;
	uint32_t total = 0U;
	uint32_t last;
	uint32_t crc = 0xFFFFFFFFU;
	uint32_t drop0;
	uint8_t ch = 0U;

	ota_uart_send_str("[OTA] erase stage area...\r\n");

	for (off = 0U; off < OTA_SLOT_SIZE; off += OTA_W25Q_SECTOR)
	{
		if (w25q_sector_erase_4k(OTA_STAGE_ADDR + off) != 0U)
		{
			ota_uart_send_str("[OTA] w25q erase timeout\r\n");
			return -1;
		}
	}

	// 清空擦除期间误残留的串口字节
	while (ota_uart_getc(&ch) != 0)
	{
	}

	ota_uart_send_str("[OTA] ready, send .bin now (idle 3s ends)\r\n");

	off = 0U;
	last = HAL_GetTick();
	drop0 = s_rx_drop;

	while (1)
	{
		if (ota_uart_getc(&ch) != 0)
		{
			s_blk_buf[n] = ch;
			n++;
			total++;
			crc = crc32_update(crc, &ch, 1U);
			last = HAL_GetTick();

			if (n == OTA_CHUNK)
			{
				if (w25q_page_program(OTA_STAGE_ADDR + off, s_blk_buf, OTA_CHUNK) != 0U)
				{
					ota_uart_send_str("[OTA] w25q program timeout\r\n");
					return -1;
				}
				off += OTA_CHUNK;
				n = 0U;

				if (off >= OTA_SLOT_SIZE)
				{
					break;
				}
			}
		}
		else if ((total > 0U) && ((HAL_GetTick() - last) >= OTA_RECV_IDLE_MS))
		{
			break;
		}
	}

	// 尾包不足 256 字节时用 0xFF 补齐写入
	if (n > 0U)
	{
		memset(&s_blk_buf[n], 0xFF, OTA_CHUNK - n);
		if (w25q_page_program(OTA_STAGE_ADDR + off, s_blk_buf, OTA_CHUNK) != 0U)
		{
			ota_uart_send_str("[OTA] w25q tail program timeout\r\n");
			return -1;
		}
	}

	snprintf(msg, sizeof(msg),
		"[OTA] recv %lu bytes, crc=0x%08lX, dropped=%lu\r\n",
		(unsigned long)total,
		(unsigned long)(~crc),
		(unsigned long)(s_rx_drop - drop0));
	ota_uart_send_str(msg);

	return (int)total;
}

// 校验 W25Q128 暂存区固件并搬运到非活动槽，随后置试启动标记
int ota_apply(void)
{
	char msg[128];
	ota_meta_t meta;
	uint8_t running;
	uint8_t target;
	uint32_t addr;
	uint8_t vec[8];
	uint32_t sp;
	uint32_t pc;
	uint8_t i;
	FLASH_EraseInitTypeDef erase;
	uint32_t sector_err = 0U;
	uint32_t off;
	uint32_t crc;

	ota_meta_load(&meta);
	if (ota_meta_is_valid(&meta) == 0)
	{
		ota_uart_send_str("[OTA] meta invalid, refuse\r\n");
		return -1;
	}

	running = ota_running_slot();
	target = (running == OTA_SLOT_A) ? OTA_SLOT_B : OTA_SLOT_A;
	addr = ota_slot_addr(target);

	// 先检查暂存区包头向量表是否合法，避免误擦目标槽
	w25q_read_data(OTA_STAGE_ADDR, vec, 8U);
	sp = (uint32_t)vec[0]
	   | ((uint32_t)vec[1] << 8)
	   | ((uint32_t)vec[2] << 16)
	   | ((uint32_t)vec[3] << 24);
	pc = (uint32_t)vec[4]
	   | ((uint32_t)vec[5] << 8)
	   | ((uint32_t)vec[6] << 16)
	   | ((uint32_t)vec[7] << 24);

	snprintf(msg, sizeof(msg),
		"[OTA] pkg sp=0x%08lX pc=0x%08lX -> slot=%s\r\n",
		(unsigned long)sp,
		(unsigned long)pc,
		(target == OTA_SLOT_A) ? "A" : "B");
	ota_uart_send_str(msg);

	for (i = 0U; i < 8U; i++)
	{
		if (vec[i] != 0xFFU)
		{
			break;
		}
	}
	if (i == 8U)
	{
		ota_uart_send_str("[OTA] bad package: empty, refuse\r\n");
		return -2;
	}

	if ((sp < 0x20000000U) || (sp > 0x20020000U))
	{
		ota_uart_send_str("[OTA] bad package: sp not in SRAM, refuse\r\n");
		return -2;
	}

	if (((pc & 0x01U) == 0U) || (pc < addr) || (pc >= (addr + OTA_SLOT_SIZE)))
	{
		ota_uart_send_str("[OTA] bad package: reset vector not in target slot, refuse\r\n");
		return -3;
	}

	snprintf(msg, sizeof(msg),
		"[OTA] apply: slot=%s -> slot=%s, %lu KB\r\n",
		(running == OTA_SLOT_A) ? "A" : "B",
		(target == OTA_SLOT_A) ? "A" : "B",
		(unsigned long)(OTA_SLOT_SIZE / 1024U));
	ota_uart_send_str(msg);

	// 1. 按 F407 扇区擦除目标槽
	HAL_FLASH_Unlock();
	__HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
	                       FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);

	erase.TypeErase = FLASH_TYPEERASE_SECTORS;
	erase.Banks = FLASH_BANK_1;
	erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;
	if (target == OTA_SLOT_A)
	{
		erase.Sector = FLASH_SECTOR_3;
		erase.NbSectors = 3U;
	}
	else
	{
		erase.Sector = FLASH_SECTOR_6;
		erase.NbSectors = 2U;
	}

	if (HAL_FLASHEx_Erase(&erase, &sector_err) != HAL_OK)
	{
		HAL_FLASH_Lock();
		snprintf(msg, sizeof(msg), "[OTA] erase fail, sector=%lu\r\n", (unsigned long)sector_err);
		ota_uart_send_str(msg);
		return -2;
	}

	// 2. 从 W25Q128 搬运整槽（208KB）写入片内 Flash
	for (off = 0U; off < OTA_SLOT_SIZE; off += OTA_CHUNK)
	{
		uint16_t j;

		w25q_read_data(OTA_STAGE_ADDR + off, s_blk_buf, OTA_CHUNK);
		for (j = 0U; j < OTA_CHUNK; j += 4U)
		{
			uint32_t w = (uint32_t)s_blk_buf[j]
			           | ((uint32_t)s_blk_buf[j + 1U] << 8)
			           | ((uint32_t)s_blk_buf[j + 2U] << 16)
			           | ((uint32_t)s_blk_buf[j + 3U] << 24);

			if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + off + j, w) != HAL_OK)
			{
				HAL_FLASH_Lock();
				snprintf(msg, sizeof(msg), "[OTA] write fail at %lu\r\n", (unsigned long)(off + j));
				ota_uart_send_str(msg);
				return -3;
			}
		}
	}

	HAL_FLASH_Lock();

	// 3. 逐块回读比对，确认写入片内 Flash 与 W25Q128 完全一致
	for (off = 0U; off < OTA_SLOT_SIZE; off += OTA_CHUNK)
	{
		w25q_read_data(OTA_STAGE_ADDR + off, s_blk_buf, OTA_CHUNK);
		if (memcmp(s_blk_buf, (const void *)(addr + off), OTA_CHUNK) != 0)
		{
			uint16_t k;

			for (k = 0U; k < OTA_CHUNK; k++)
			{
				if (*(const uint8_t *)(addr + off + k) != s_blk_buf[k])
				{
					break;
				}
			}

			snprintf(msg, sizeof(msg),
				"[OTA] verify fail @%lu flash=0x%02X w25q=0x%02X\r\n",
				(unsigned long)(off + k),
				(unsigned int)(*(const uint8_t *)(addr + off + k)),
				(unsigned int)s_blk_buf[k]);
			ota_uart_send_str(msg);
			return -4;
		}
	}

	crc = crc32_flash(addr, OTA_SLOT_SIZE);
	snprintf(msg, sizeof(msg), "[OTA] verify ok, crc=0x%08lX\r\n", (unsigned long)crc);
	ota_uart_send_str(msg);

	// 4. 更新扇区 2 元数据并置 trial=1 等待新固件自确认
	if (target == OTA_SLOT_A)
	{
		meta.crc_a = crc;
	}
	else
	{
		meta.crc_b = crc;
	}
	meta.active_slot = target;
	meta.trial = 1U;
	meta.boot_count = 0U;
	meta.ota_req = 0U;

	if (ota_meta_save(&meta) != 0)
	{
		ota_uart_send_str("[OTA] meta save fail\r\n");
		return -5;
	}

	snprintf(msg, sizeof(msg),
		"[OTA] meta saved: slot=%u trial=1 crc=0x%08lX\r\n",
		(unsigned int)meta.active_slot,
		(unsigned long)crc);
	ota_uart_send_str(msg);
	ota_uart_send_str("[OTA] done, reboot to take effect\r\n");

	return 0;
}
