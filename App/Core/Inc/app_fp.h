#ifndef __APP_FP_H                                          // 防止头文件被重复包含
#define __APP_FP_H

#include "main.h"                                           // HAL 引脚定义与标准整数类型

#define FP_MIN_SCORE        100U                            // 匹配分数下限：AS608 满分约 1999，低于 100 视为不可靠拒开

#define FP_ST_IDLE          0U                              // 指纹状态：待机等待按压
#define FP_ST_MATCH         1U                              // 指纹状态：识别成功已请求开锁
#define FP_ST_NOMATCH       2U                              // 指纹状态：库里没匹配上
#define FP_ST_LOWSCORE      3U                              // 指纹状态：匹配但得分太低被拒
#define FP_ST_OFFLINE       4U                              // 指纹状态：模块未应答或掉线
#define FP_ST_ENROLL        5U                              // 指纹状态：正在引导录指纹中

extern volatile uint8_t g_fp_state;                         // 当前指纹状态码（OLED 第 3 行读取）
extern volatile uint16_t g_fp_score;                        // 最近一次匹配到的指纹分数
extern volatile uint16_t g_fp_page;                         // 最近一次命中的指纹页号
extern volatile uint16_t g_fp_count;                        // 指纹库里当前已录入的模板数量

void app_fp_start(void);                                    // 创建 AS608 指纹监控与业务任务
void app_fp_req_info(void);                                 // 请求串口报告指纹模块在线状态与模板数量
void app_fp_req_enroll(void);                               // 请求触发一次新指纹录入流程
void app_fp_req_clear(void);                                // 请求清空全部已录入指纹模板

#endif
