#ifndef __OTA_SERVICE_H
#define __OTA_SERVICE_H

#include <stdint.h>

// W25Q128 外部 Flash 暂存区起始地址（208KB）
#define OTA_STAGE_ADDR     0x000000U

// 启动调试串口中断接收并初始化环形缓冲
void ota_uart_init(void);

// 非阻塞从串口接收环形缓冲取一个字节（有数据返回 1，无数据返回 0）
int ota_uart_getc(uint8_t *ch);

// 通过调试串口阻塞发送字符串
void ota_uart_send_str(const char *str);

// 通过串口接收升级包并写入 W25Q128 暂存区（返回接收字节数，失败返回 -1）
int ota_recv_package(void);

// 将 W25Q128 暂存区固件校验后搬运到非活动槽并更新元数据（成功返回 0）
int ota_apply(void);

#endif
