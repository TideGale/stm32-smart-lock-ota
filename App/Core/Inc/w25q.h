#ifndef __W25Q_H                                            // 防止头文件被重复包含
#define __W25Q_H

#include <stdint.h>                                         // uint8_t / uint16_t / uint32_t 标准类型

uint32_t w25q_read_jedec_id(void);                          // 读取 W25Q128 芯片 JEDEC ID（正常返回 0xEF4018）
uint8_t w25q_sector_erase_4k(uint32_t addr);                // 擦除指定地址所在的 4KB 扇区（0 成功，1 超时）
uint8_t w25q_page_program(uint32_t addr, const uint8_t *buf, uint16_t len);  // 按页写入不超过 256 字节数据（0 成功，1 超时）
void w25q_read_data(uint32_t addr, uint8_t *buf, uint16_t len);  // 从指定地址连续读出一段数据到缓冲区

#endif
