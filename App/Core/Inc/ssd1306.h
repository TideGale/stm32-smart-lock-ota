#ifndef __SSD1306_H                                         // 防止头文件被重复包含
#define __SSD1306_H

#include "main.h"                                           // HAL_I2C 句柄与基础定长类型

#define SSD1306_I2C_ADDR    0x78U                           // SSD1306 7 位地址 0x3C 左移 1 位后的 HAL 8 位写地址
#define SSD1306_WIDTH       128U                            // OLED 水平像素宽度（128 列）
#define SSD1306_HEIGHT      64U                             // OLED 垂直像素高度（64 行）
#define SSD1306_PAGES       8U                              // SSD1306 页数（每页高 8 像素，共 8 页）

void ssd1306_init(I2C_HandleTypeDef *hi2c);                 // 初始化 I2C OLED 并清空全屏显存
void ssd1306_clear(void);                                   // 把本地 1024 字节显存清成全黑
void ssd1306_fill_page(uint8_t page, uint8_t val);          // 把指定一页（128 列）全填成同一字节花纹
void ssd1306_draw_char(uint8_t x, uint8_t page, char c);    // 在 (x, page) 处向显存写一个 6x8 ASCII 字符
void ssd1306_draw_string(uint8_t x, uint8_t page, const char *s);  // 在指定页从列 x 起绘制字符串到显存
void ssd1306_refresh_page(uint8_t page);                    // 只把发生变化的那一页（128 字节）刷到屏幕上
void ssd1306_refresh(void);                                 // 全屏 8 页一次性刷到 OLED
uint32_t ssd1306_err_count(void);                           // 查询累计 I2C 传输失败次数，用来判断屏幕是否掉线
void ssd1306_bus_recover(void);                             // I2C 总线卡死时复位 I2C1 状态机并清错计数

#endif
