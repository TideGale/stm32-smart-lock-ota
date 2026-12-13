#ifndef __PERIPH_TEST_H                                     // 防止头文件被重复包含
#define __PERIPH_TEST_H

#include <stdint.h>                                         // uint8_t 等定长类型

void periph_esp_init(void);                                 // 使能 ESP-01S 并开启 USART3 中断接收
void periph_esp_rx_isr(void);                               // 给 USART3 收完 1 字节回调调用：入队并续挂接收
void periph_esp_err_isr(void);                              // 给 USART3 出错回调调用：清错误标志并续挂接收
void periph_esp_test(void);                                 // 向 ESP-01S 发 AT 和 AT+GMR 查通信与版本
void periph_oled_test(void);                                // 探查 I2C1 上的 OLED（0x3C）并画棋盘格边框图案
void periph_as608_test(void);                               // 通过 UART4（57600）给 AS608 发默认密码握手包验收
char periph_keypad_poll(uint8_t *out_r, uint8_t *out_c);    // 非阻塞扫描 4x4 矩阵键盘，按稳返回键字符（没按返回 0）
void periph_print_sensors(void);                            // 打印门磁、指纹触摸、强制 OTA 与 Wi-Fi 使能脚电平

#endif
