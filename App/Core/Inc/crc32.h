#ifndef __CRC32_H
#define __CRC32_H

#include <stdint.h>

// 计算内存缓冲区的 IEEE CRC32 校验值
uint32_t crc32_calc(const uint8_t *data, uint32_t len);

// 计算片内 Flash 指定地址区间的 IEEE CRC32 校验值
uint32_t crc32_flash(uint32_t addr, uint32_t len);

#endif
