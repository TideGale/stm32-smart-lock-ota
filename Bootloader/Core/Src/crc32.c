#include "crc32.h"                                          // 本模块的函数声明

#define CRC32_POLY          0xEDB88320U                     // 生成多项式的位反转写法（对应标准 0x04C11DB7）

uint32_t crc32_update(uint32_t crc, const uint8_t *data, uint32_t len)  // 在已有 CRC 中间值上继续流式算一段数据（收尾前不取反）
{
	uint32_t i;                                             // 字节循环下标
	int b;                                                  // 比特循环下标（0 到 7）

	for (i = 0U; i < len; i++)                              // 逐个字节放进 CRC 里搅合
	{
		crc ^= data[i];                                     // 当前字节先异或进低 8 位
		for (b = 0; b < 8; b++)                             // 一个字节掰开 8 位依次处理
		{
			if ((crc & 1U) != 0U)                           // 最低位是 1 就要除以多项式
			{
				crc = (crc >> 1) ^ CRC32_POLY;              // 右移 1 位再异或多项式
			}
			else                                            // 最低位是 0 不用除
			{
				crc >>= 1;                                  // 直接右移 1 位
			}
		}
	}

	return crc;                                             // 返回中间态 CRC，方便下一包接着算
}

uint32_t crc32_calc(const uint8_t *data, uint32_t len)      // 一次性算完一整块内存的标准 IEEE CRC32
{
	return ~crc32_update(0xFFFFFFFFU, data, len);           // 初值全 1 跑完一遍，最后整体按位取反
}

uint32_t crc32_flash(uint32_t addr, uint32_t len)           // 直接算片内 Flash 从 addr 起 len 字节的 CRC32
{
	// STM32 的片内 Flash 是直接挂在总线上的，强转成指针就能像内存一样读
	return crc32_calc((const uint8_t *)addr, len);          // 交给上面的内存版函数统一算
}
