#ifndef __OTA_SERVICE_H                                     // 防止头文件被重复包含
#define __OTA_SERVICE_H

#include <stdint.h>                                         // uint8_t 等定长整数类型

#define OTA_STAGE_ADDR      0x000000U                       // 外部 W25Q128 暂存固件的起始地址（占用 208KB）

void ota_uart_init(void);                                   // 开启调试串口中断接收并清空环形缓冲
int ota_uart_getc(uint8_t *ch);                             // 非阻塞从环形缓冲取 1 字节（1 取到，0 缓冲空）
void ota_uart_send_str(const char *str);                    // 通过调试串口阻塞发送字符串
int ota_recv_package(void);                                 // 从串口流式收包存进 W25Q128 暂存区（返回总字节数，-1 失败）
int ota_apply(void);                                        // 校验暂存区固件并搬运到非活动槽，再标记试启动（0 成功）

#endif
