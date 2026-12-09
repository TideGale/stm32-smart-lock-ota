#include "crc32.h"

#define CRC32_POLY 0xEDB88320U

// 按字节逐位计算标准 IEEE CRC32
uint32_t crc32_calc(const uint8_t *data, uint32_t len)
{
	uint32_t crc = 0xFFFFFFFFU;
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

	return ~crc;
}

// 直接映射片内 Flash 地址计算 CRC32
uint32_t crc32_flash(uint32_t addr, uint32_t len)
{
	return crc32_calc((const uint8_t *)addr, len);
}
