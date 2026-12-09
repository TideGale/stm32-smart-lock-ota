#ifndef __OTA_META_H
#define __OTA_META_H

#include <stdint.h>

// F407 512KB Flash 分区表（A 槽 208KB，B 槽 256KB，统一按 A 槽上限校验）
#define OTA_BOOT_ADDR      0x08000000U
#define OTA_META_ADDR      0x08008000U
#define OTA_SLOT_A_ADDR    0x0800C000U
#define OTA_SLOT_B_ADDR    0x08040000U
#define OTA_SLOT_SIZE      0x34000U
#define OTA_META_MAGIC     0x5A5AA5A5U

// 槽位编号
#define OTA_SLOT_A         0U
#define OTA_SLOT_B         1U

// 存放在扇区 2 的 OTA 元数据结构（共 24 字节，4 字节对齐）
typedef struct
{
	uint32_t magic;
	uint8_t active_slot;
	uint8_t trial;
	uint16_t boot_count;
	uint32_t crc_a;
	uint32_t crc_b;
	uint8_t ota_req;
	uint8_t reserved[3];
	uint32_t crc_meta;
} ota_meta_t;

// 从片内 Flash 扇区 2 读取元数据
void ota_meta_load(ota_meta_t *m);

// 擦除扇区 2 并写入元数据（返回 0 成功，-1 失败）
int ota_meta_save(const ota_meta_t *m);

// 检查魔数、自校验 CRC 与槽位编号是否合法（合法返回 1）
int ota_meta_is_valid(const ota_meta_t *m);

// 填充首次上电默认元数据（默认启动 A 槽）
void ota_meta_set_default(ota_meta_t *m);

// 根据槽位编号返回对应 Flash 起始地址
uint32_t ota_slot_addr(uint8_t slot);

#endif
