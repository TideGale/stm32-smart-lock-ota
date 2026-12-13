#ifndef __LOCK_H                                            // 防止头文件被重复包含
#define __LOCK_H

#include "main.h"                                           // HAL 引脚定义与标准整数类型

#define SRC_PASS            1U                              // 开锁来源：实体键盘密码
#define SRC_FP              2U                              // 开锁来源：AS608 指纹
#define SRC_NET             3U                              // 开锁来源：远程串口或 MQTT 网络

#define LOCK_STATE_CLOSED   0U                              // 锁体状态：已落锁关闭
#define LOCK_STATE_OPEN     1U                              // 锁体状态：通电开锁中

void lock_start(void);                                      // 创建锁体互斥锁与自动落锁/门磁监测任务
void lock_open(uint32_t ms);                                // 驱动 PE0 开锁指定毫秒，到点自动关闭
void lock_close(void);                                      // 立即拉低 PE0 落锁
uint8_t lock_is_open(void);                                 // 判断当前是否正处于开锁状态（1=开着，0=关着）
void lock_request(uint8_t src);                             // 所有开锁渠道统一走这个带互斥锁的入口
void lock_beep(uint32_t ms);                                // 在任务环境里让 PD9 蜂鸣器短响 ms 毫秒
void lock_selftest(void);                                   // 自检继电器开锁 1 秒再关闭

uint8_t lock_get_state(void);                               // 查当前锁体开闭状态（0 关 / 1 开）
uint8_t lock_get_last_src(void);                            // 查最近一次是谁开的锁（PASS / FP / NET）
uint32_t lock_get_open_count(void);                         // 查上电以来的累计开锁次数
uint16_t lock_get_remain_s(void);                           // 查距离本次自动落锁还剩多少秒
uint8_t lock_get_door_state(void);                          // 查门磁 PC6 当前实时电平（0/1）

#endif
