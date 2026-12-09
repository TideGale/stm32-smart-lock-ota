#ifndef __W25Q_H
#define __W25Q_H

#include <stdint.h>

// 读取 W25Q128 JEDEC ID，正常返回 0xEF4018
uint32_t w25q_read_jedec_id(void);

// 擦除指定地址所在的 4KB 扇区（成功返回 0，超时返回 1）
uint8_t w25q_sector_erase_4k(uint32_t addr);

// 按页写入不超过 256 字节数据（成功返回 0，超时返回 1）
uint8_t w25q_page_program(uint32_t addr, const uint8_t *buf, uint16_t len);

// 从指定地址连续读取数据到缓冲区
void w25q_read_data(uint32_t addr, uint8_t *buf, uint16_t len);

#endif
