#ifndef __CRC32_H                                           // 防止头文件被重复包含
#define __CRC32_H

#include <stdint.h>                                         // uint32_t / uint8_t 标准定长类型

uint32_t crc32_update(uint32_t crc, const uint8_t *data, uint32_t len);  // 流式增量算 CRC32（初值传 0xFFFFFFFFU，收尾调用方自取反）
uint32_t crc32_calc(const uint8_t *data, uint32_t len);     // 一次性算内存块的 IEEE CRC32 校验值
uint32_t crc32_flash(uint32_t addr, uint32_t len);          // 直接对片内 Flash 指定地址段算 CRC32

#endif
