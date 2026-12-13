#ifndef __OTA_META_H                                        // 防止头文件被重复包含
#define __OTA_META_H

#include <stdint.h>                                         // uint8_t / uint16_t / uint32_t 标准类型

// F407 512KB Flash 分区表（A 槽 208KB，B 槽 256KB，统一按较小槽 208KB 校验对齐）
#define OTA_BOOT_ADDR       0x08000000U                     // Bootloader 起始地址（扇区 0~1，共 32KB）
#define OTA_META_ADDR       0x08008000U                     // 元数据起始地址（扇区 2，共 16KB）
#define OTA_SLOT_A_ADDR     0x0800C000U                     // App A 槽起始地址（扇区 3~5，共 208KB）
#define OTA_SLOT_B_ADDR     0x08040000U                     // App B 槽起始地址（扇区 6~7，共 256KB）
#define OTA_SLOT_SIZE       0x34000U                        // 统一按 208KB（212992 字节）算槽位有效校验范围
#define OTA_META_MAGIC      0x5A5AA5A5U                     // 元数据魔数，用来认是不是有效元数据

// 槽位编号定义
#define OTA_SLOT_A          0U                              // 0 号表示 A 槽
#define OTA_SLOT_B          1U                              // 1 号表示 B 槽

// 存在片内扇区 2 的升级状态结构体（总长 24 字节，4 字节对齐）
typedef struct
{
	uint32_t magic;                                         // 固定魔数 0x5A5AA5A5，认身份用
	uint8_t active_slot;                                    // 当前打算启动哪一槽（0=A，1=B）
	uint8_t trial;                                          // 试启动标记：1 表示刚升级完正试跑，等 App 自确认
	uint16_t boot_count;                                    // 试启动阶段连续重启计数，满 3 次没确认就回滚
	uint32_t crc_a;                                         // A 槽整槽 CRC32 校验值（0 表示还没登记过）
	uint32_t crc_b;                                         // B 槽整槽 CRC32 校验值（0 表示还没登记过）
	uint8_t ota_req;                                        // 升级请求标记（预留给网络升级通知用）
	uint8_t reserved[3];                                    // 凑满 4 字节对齐的保留字节，统一填 0
	uint32_t crc_meta;                                      // 前 20 字节的 CRC32 自校验值，防掉电写坏
} ota_meta_t;

void ota_meta_load(ota_meta_t *m);                          // 从片内 Flash 扇区 2 读出元数据到结构体
int ota_meta_save(const ota_meta_t *m);                     // 擦掉扇区 2 并写入新元数据（0 成功，-1 失败）
int ota_meta_is_valid(const ota_meta_t *m);                 // 三重校验元数据可不可信（1 可信，0 不可信）
void ota_meta_set_default(ota_meta_t *m);                   // 第一次上电时填一套出厂默认参数（默认进 A 槽）
uint32_t ota_slot_addr(uint8_t slot);                       // 把槽位号（0/1）转成对应的 Flash 起始地址

#endif
