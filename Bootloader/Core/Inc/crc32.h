#ifndef __CRC32_H
#define __CRC32_H

#include <stdint.h>

// 流式累积计算 CRC32 中间态（调用方初值传 0xFFFFFFFFU，结束时自行取反）
uint32_t crc32_update(uint32_t crc, const uint8_t *data, uint32_t len);

// 计算内存缓冲区的 IEEE CRC32 校验值
uint32_t crc32_calc(const uint8_t *data, uint32_t len);

// 计算片内 Flash 指定地址区间的 IEEE CRC32 校验值
uint32_t crc32_flash(uint32_t addr, uint32_t len);

#endif
