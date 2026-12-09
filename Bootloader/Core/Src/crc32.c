#include "crc32.h"

#define CRC32_POLY 0xEDB88320U

// 在给定 CRC 中间值上继续增量计算一段字节（不取反）
uint32_t crc32_update(uint32_t crc, const uint8_t *data, uint32_t len)
{
	uint32_t i;
	int b;

	for (i = 0U; i < len; i++)
	{
		crc ^= data[i];
		for (b = 0; b < 8; b++)
		{
			if ((crc & 1U) != 0U)
			{
				crc = (crc >> 1) ^ CRC32_POLY;
			}
			else
			{
				crc >>= 1;
			}
		}
	}

	return crc;
}

// 计算完整内存缓冲区的标准 IEEE CRC32
uint32_t crc32_calc(const uint8_t *data, uint32_t len)
{
	return ~crc32_update(0xFFFFFFFFU, data, len);
}

// 直接映射片内 Flash 地址计算 CRC32
uint32_t crc32_flash(uint32_t addr, uint32_t len)
{
	return crc32_calc((const uint8_t *)addr, len);
}
