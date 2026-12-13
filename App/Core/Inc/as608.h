#ifndef __AS608_H                                           // 防止头文件被重复包含
#define __AS608_H

#include "main.h"                                           // HAL 基础类型定义

#define AS608_OK            0x00U                           // 指令执行成功确认码
#define AS608_NO_FINGER     0x02U                           // 传感器表面没有检测到手指
#define AS608_NO_MATCH      0x08U                           // 指纹特征与模板不匹配
#define AS608_NOT_FOUND     0x09U                           // 指纹库中没有搜到匹配模板
#define AS608_ERR_COMM      0xFFU                           // 串口通信超时或应答包异常

uint8_t as608_init(void);                                   // 用默认口令握手测试 AS608 是否在线
uint8_t as608_count(uint16_t *cnt);                         // 读取模块当前已存指纹模板数量
uint8_t as608_search(uint16_t *page, uint16_t *score);      // 采集一次指纹并在库里搜索匹配页号和分数
uint8_t as608_enroll(uint16_t page);                        // 采集两次同一手指并合成模板存入指定页号
uint8_t as608_delete(uint16_t page, uint16_t count);        // 从指定页号起删除 count 个指纹模板
uint8_t as608_empty(void);                                  // 清空模块内部全部已存指纹模板

#endif
