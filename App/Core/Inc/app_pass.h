#ifndef __APP_PASS_H                                        // 防止头文件被重复包含
#define __APP_PASS_H

#include "main.h"                                           // 基础定长整数类型

#define PASS_LEN            4U                              // 开门密码固定位数（4 位）
#define PASS_BUF_MAX        PASS_LEN                        // 输入缓冲上限与密码长度一致，多按不再追加
#define PASS_CODE           "1234"                          // 默认开锁密码（测试期间固定为 1234）
#define PASS_MAX_FAIL       3U                              // 连续输错几次触发密码锁定
#define PASS_LOCK_MS        30000U                          // 锁定持续时间 30 秒（方便实测倒计时解锁）

extern volatile uint8_t g_pass_len;                         // 当前已输入密码位数（供 OLED 读取显示）
extern volatile char g_pass_disp[8];                        // 当前已输入字符（明文便于调试核对）
extern volatile uint8_t g_pass_locked;                      // 是否正处于输错锁定倒计时中（1=锁定，0=正常）
extern volatile uint16_t g_pass_remain_s;                   // 锁定状态剩余解封秒数

void app_pass_start(void);                                  // 清空密码状态并创建密码验证任务

#endif
