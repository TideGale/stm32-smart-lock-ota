#ifndef __ESP8266_H                                         // 防止头文件被重复包含
#define __ESP8266_H

#include "main.h"                                           // HAL 引脚定义与标准整数类型

#define ESP_ST_OFF          0U                              // 网络状态：模块未应答或掉线
#define ESP_ST_AT           1U                              // 网络状态：AT 握手成功，还没连上 Wi-Fi
#define ESP_ST_WIFI         2U                              // 网络状态：Wi-Fi 已连接，还没连上 MQTT
#define ESP_ST_MQTT         3U                              // 网络状态：MQTT 已连接并完成订阅

extern volatile uint8_t g_esp_state;                        // 当前联网状态（OLED 第 4 行读取）

void esp_start(void);                                       // 初始化模块状态并拉起 ESP-01S 联网与 MQTT 任务
void esp_rx_isr(void);                                      // 供 USART3 收完 1 字节中断回调调用：入队并续挂接收
void esp_err_isr(void);                                     // 供 USART3 出错中断回调调用：清错误标志并续挂接收
void esp_publish_state(const char *evt);                    // 异步上报一条门锁状态到 lock/state
void esp_req_status(void);                                  // 供串口 E 命令触发：打印当前联网与 Broker 状态

#endif
