#include "ssd1306.h"                                        // 本模块宏与对外函数声明
#include "FreeRTOS.h"                                       // FreeRTOS 内核定义
#include "task.h"                                           // vTaskDelay 任务级毫秒延时
#include <string.h>                                         // memset / memcpy 操作显存缓冲

static I2C_HandleTypeDef *s_hi2c = NULL;                    // 保存传进来的 I2C1 句柄指针
static uint8_t s_fb[SSD1306_WIDTH * SSD1306_PAGES];         // 1024 字节本地显存（8 页 x 128 列）
static uint32_t s_err = 0U;                                 // I2C 传输失败次数统计，判断总线是否挂掉

static const uint8_t s_font6x8[95][6] =                     // 6x8 标准 ASCII 字模表（从空格 0x20 到 ~ 0x7E，共 95 个字符）
{
	{0x00,0x00,0x00,0x00,0x00,0x00},                        // 空格
	{0x00,0x00,0x00,0x2F,0x00,0x00},                        // !
	{0x00,0x00,0x07,0x00,0x07,0x00},                        // "
	{0x00,0x14,0x7F,0x14,0x7F,0x14},                        // #
	{0x00,0x24,0x2A,0x7F,0x2A,0x12},                        // $
	{0x00,0x23,0x13,0x08,0x64,0x62},                        // %
	{0x00,0x36,0x49,0x55,0x22,0x50},                        // &
	{0x00,0x00,0x00,0x07,0x00,0x00},                        // '
	{0x00,0x00,0x1C,0x22,0x41,0x00},                        // (
	{0x00,0x00,0x41,0x22,0x1C,0x00},                        // )
	{0x00,0x14,0x08,0x3E,0x08,0x14},                        // *
	{0x00,0x08,0x08,0x3E,0x08,0x08},                        // +
	{0x00,0x00,0x00,0xA0,0x60,0x00},                        // ,
	{0x00,0x08,0x08,0x08,0x08,0x08},                        // -
	{0x00,0x00,0x60,0x60,0x00,0x00},                        // .
	{0x00,0x20,0x10,0x08,0x04,0x02},                        // /
	{0x00,0x3E,0x51,0x49,0x45,0x3E},                        // 0
	{0x00,0x00,0x42,0x7F,0x40,0x00},                        // 1
	{0x00,0x42,0x61,0x51,0x49,0x46},                        // 2
	{0x00,0x21,0x41,0x45,0x4B,0x31},                        // 3
	{0x00,0x18,0x14,0x12,0x7F,0x10},                        // 4
	{0x00,0x27,0x45,0x45,0x45,0x39},                        // 5
	{0x00,0x3C,0x4A,0x49,0x49,0x30},                        // 6
	{0x00,0x01,0x71,0x09,0x05,0x03},                        // 7
	{0x00,0x36,0x49,0x49,0x49,0x36},                        // 8
	{0x00,0x06,0x49,0x49,0x29,0x1E},                        // 9
	{0x00,0x00,0x36,0x36,0x00,0x00},                        // :
	{0x00,0x00,0x56,0x36,0x00,0x00},                        // ;
	{0x00,0x08,0x14,0x22,0x41,0x00},                        // <
	{0x00,0x14,0x14,0x14,0x14,0x14},                        // =
	{0x00,0x00,0x41,0x22,0x14,0x08},                        // >
	{0x00,0x02,0x01,0x51,0x09,0x06},                        // ?
	{0x00,0x3E,0x49,0x55,0x59,0x2E},                        // @
	{0x00,0x7C,0x12,0x11,0x12,0x7C},                        // A
	{0x00,0x7F,0x49,0x49,0x49,0x36},                        // B
	{0x00,0x3E,0x41,0x41,0x41,0x22},                        // C
	{0x00,0x7F,0x41,0x41,0x22,0x1C},                        // D
	{0x00,0x7F,0x49,0x49,0x49,0x41},                        // E
	{0x00,0x7F,0x09,0x09,0x09,0x01},                        // F
	{0x00,0x3E,0x41,0x49,0x49,0x7A},                        // G
	{0x00,0x7F,0x08,0x08,0x08,0x7F},                        // H
	{0x00,0x00,0x41,0x7F,0x41,0x00},                        // I
	{0x00,0x20,0x40,0x41,0x3F,0x01},                        // J
	{0x00,0x7F,0x08,0x14,0x22,0x41},                        // K
	{0x00,0x7F,0x40,0x40,0x40,0x40},                        // L
	{0x00,0x7F,0x02,0x0C,0x02,0x7F},                        // M
	{0x00,0x7F,0x04,0x08,0x10,0x7F},                        // N
	{0x00,0x3E,0x41,0x41,0x41,0x3E},                        // O
	{0x00,0x7F,0x09,0x09,0x09,0x06},                        // P
	{0x00,0x3E,0x41,0x51,0x21,0x5E},                        // Q
	{0x00,0x7F,0x09,0x19,0x29,0x46},                        // R
	{0x00,0x46,0x49,0x49,0x49,0x31},                        // S
	{0x00,0x01,0x01,0x7F,0x01,0x01},                        // T
	{0x00,0x3F,0x40,0x40,0x40,0x3F},                        // U
	{0x00,0x1F,0x20,0x40,0x20,0x1F},                        // V
	{0x00,0x3F,0x40,0x38,0x40,0x3F},                        // W
	{0x00,0x63,0x14,0x08,0x14,0x63},                        // X
	{0x00,0x07,0x08,0x70,0x08,0x07},                        // Y
	{0x00,0x61,0x51,0x49,0x45,0x43},                        // Z
	{0x00,0x00,0x7F,0x41,0x41,0x00},                        // [
	{0x00,0x02,0x04,0x08,0x10,0x20},                        // 反斜杠
	{0x00,0x00,0x41,0x41,0x7F,0x00},                        // ]
	{0x00,0x04,0x02,0x01,0x02,0x04},                        // ^
	{0x00,0x40,0x40,0x40,0x40,0x40},                        // _
	{0x00,0x00,0x01,0x02,0x04,0x00},                        // `
	{0x00,0x20,0x54,0x54,0x54,0x78},                        // a
	{0x00,0x7F,0x48,0x44,0x44,0x38},                        // b
	{0x00,0x38,0x44,0x44,0x44,0x20},                        // c
	{0x00,0x38,0x44,0x44,0x48,0x7F},                        // d
	{0x00,0x38,0x54,0x54,0x54,0x18},                        // e
	{0x00,0x08,0x7E,0x09,0x01,0x02},                        // f
	{0x00,0x18,0xA4,0xA4,0xA4,0x7C},                        // g
	{0x00,0x7F,0x08,0x04,0x04,0x78},                        // h
	{0x00,0x00,0x44,0x7D,0x40,0x00},                        // i
	{0x00,0x40,0x80,0x84,0x7D,0x00},                        // j
	{0x00,0x7F,0x10,0x28,0x44,0x00},                        // k
	{0x00,0x00,0x41,0x7F,0x40,0x00},                        // l
	{0x00,0x7C,0x04,0x18,0x04,0x78},                        // m
	{0x00,0x7C,0x08,0x04,0x04,0x78},                        // n
	{0x00,0x38,0x44,0x44,0x44,0x38},                        // o
	{0x00,0xFC,0x24,0x24,0x24,0x18},                        // p
	{0x00,0x18,0x24,0x24,0x18,0xFC},                        // q
	{0x00,0x7C,0x08,0x04,0x04,0x08},                        // r
	{0x00,0x48,0x54,0x54,0x54,0x20},                        // s
	{0x00,0x04,0x3F,0x44,0x40,0x20},                        // t
	{0x00,0x3C,0x40,0x40,0x20,0x7C},                        // u
	{0x00,0x1C,0x20,0x40,0x20,0x1C},                        // v
	{0x00,0x3C,0x40,0x30,0x40,0x3C},                        // w
	{0x00,0x44,0x28,0x10,0x28,0x44},                        // x
	{0x00,0x1C,0xA0,0xA0,0xA0,0x7C},                        // y
	{0x00,0x44,0x64,0x54,0x4C,0x44},                        // z
	{0x00,0x00,0x08,0x7F,0x41,0x00},                        // {
	{0x00,0x00,0x00,0x7F,0x00,0x00},                        // |
	{0x00,0x00,0x41,0x7F,0x08,0x00},                        // }
	{0x00,0x08,0x04,0x08,0x10,0x08}                         // ~
};

static void ssd1306_write_cmd(uint8_t cmd)                  // 给 SSD1306 发 1 个控制命令字节
{
	uint8_t buf[2];                                         // [控制字节 0x00, 命令字]

	buf[0] = 0x00U;                                         // 0x00 表示后面一字节是命令不是图像像素
	buf[1] = cmd;                                           // 要发的命令码
	if (HAL_I2C_Master_Transmit(s_hi2c, SSD1306_I2C_ADDR, buf, 2U, 100U) != HAL_OK)  // 通过 I2C1 发送命令
	{
		s_err++;                                            // 失败则记一次错误，供 OLED 任务检测恢复
	}
}

static void ssd1306_write_data(const uint8_t *data, uint16_t len)  // 给 SSD1306 发一段显存像素数据
{
	uint8_t buf[1U + SSD1306_WIDTH];                        // 1 字节数据标志 + 最多一页 128 列像素

	buf[0] = 0x40U;                                         // 0x40 表示后面全是要刷进显存的像素字节
	memcpy(&buf[1], data, len);                             // 拷贝本页像素数据到发送缓冲

	if (HAL_I2C_Master_Transmit(s_hi2c, SSD1306_I2C_ADDR, buf, (uint16_t)(len + 1U), 100U) != HAL_OK)  // 发送整页数据
	{
		s_err++;                                            // 发送失败记一笔错误
	}
}

uint32_t ssd1306_err_count(void)                            // 读出当前累计 I2C 错误数
{
	return s_err;                                           // 返回错误计数
}

void ssd1306_bus_recover(void)                              // I2C 总线异常时重新初始化救活屏幕
{
	if (s_hi2c == NULL)                                     // 还没初始化过就不动
	{
		return;                                             // 直接返回
	}

	HAL_I2C_DeInit(s_hi2c);                                 // 先卸载 I2C1 外设
	vTaskDelay(pdMS_TO_TICKS(10U));                         // 任务内让出 CPU 10ms 等总线电平回稳（不占用 HAL_Delay）
	HAL_I2C_Init(s_hi2c);                                   // 重新初始化 I2C1
	s_err = 0U;                                             // 清零错误计数
}

void ssd1306_init(I2C_HandleTypeDef *hi2c)                  // 初始化 OLED 寄存器并清屏点亮
{
	static const uint8_t init_cmds[] =                      // SSD1306 128x64 标准开机配置序列
	{
		0xAEU,                                              // 关显示
		0x20U, 0x02U,                                       // 页寻址模式
		0xB0U,                                              // 起始页 0
		0xC8U,                                              // COM 反向扫描（上下正放）
		0x00U, 0x10U,                                       // 列地址高低位清零
		0x40U,                                              // 显示起始行 0
		0x81U, 0xCFU,                                       // 设置对比度
		0xA1U,                                              // 段重映射（左右正放）
		0xA6U,                                              // 正常显示（非反白）
		0xA8U, 0x3FU,                                       // 复用率 1/64（64 行）
		0xA4U,                                              // 按显存 RAM 内容显示
		0xD3U, 0x00U,                                       // 显示垂直偏移 0
		0xD5U, 0x80U,                                       // 振荡器分频
		0xD9U, 0xF1U,                                       // 预充电周期
		0xDAU, 0x12U,                                       // COM 引脚硬件配置
		0xDBU, 0x40U,                                       // VCOMH 电平
		0x8DU, 0x14U,                                       // 打开内部电荷泵升压
		0xAFU                                               // 正式开启屏幕显示
	};
	uint16_t i;                                             // 初始化命令循环下标（C89 块首声明）

	s_hi2c = hi2c;                                          // 记住使用的 I2C 句柄
	s_err = 0U;                                             // 清空历史错误计数
	vTaskDelay(pdMS_TO_TICKS(100U));                        // 任务内等 OLED 模块上电稳压 100ms（避免调度前 BASEPRI 卡死）

	for (i = 0U; i < (uint16_t)sizeof(init_cmds); i++)      // 逐字节发送配置命令
	{
		ssd1306_write_cmd(init_cmds[i]);                    // 写一条命令
	}

	ssd1306_clear();                                        // 清空本地显存
	ssd1306_refresh();                                      // 刷一次全黑画面把杂点清掉
}

void ssd1306_clear(void)                                    // 全屏本地显存清零
{
	memset(s_fb, 0, sizeof(s_fb));                          // 1024 字节全写 0
}

void ssd1306_fill_page(uint8_t page, uint8_t val)           // 整页填充指定字节（常用 0 清空一行）
{
	if (page >= SSD1306_PAGES)                              // 越界保护，防止写飞显存数组
	{
		return;                                             // 忽略非法页号
	}

	memset(&s_fb[page * SSD1306_WIDTH], val, SSD1306_WIDTH);  // 填充该页全部 128 列
}

void ssd1306_draw_char(uint8_t x, uint8_t page, char c)     // 把一个 ASCII 字符的点阵写进显存
{
	if ((page >= SSD1306_PAGES) || ((x + 6U) > SSD1306_WIDTH))  // 越出屏幕右边界或下边界直接丢掉
	{
		return;                                             // 越界退出
	}

	if ((c < ' ') || (c > '~'))                             // 非可打印字符统一按空格画
	{
		c = ' ';                                            // 替换成空格
	}

	memcpy(&s_fb[(page * SSD1306_WIDTH) + x], s_font6x8[(uint8_t)c - ' '], 6U);  // 拷贝 6 列字模进显存
}

void ssd1306_draw_string(uint8_t x, uint8_t page, const char *s)  // 从坐标 (x, page) 开始横着画一串字
{
	while ((*s != '\0') && ((x + 6U) <= SSD1306_WIDTH))     // 没到字符串尾且屏幕还放得下就继续画
	{
		ssd1306_draw_char(x, page, *s);                     // 画当前字符
		x = (uint8_t)(x + 6U);                              // 光标右移 6 列（一个字符宽）
		s++;                                                // 指向下一个字符
	}
}

void ssd1306_refresh_page(uint8_t page)                     // 只向 OLED 推送第 page 页的 128 字节
{
	if (page >= SSD1306_PAGES)                              // 页号合法性检查
	{
		return;                                             // 非法页直接退出
	}

	ssd1306_write_cmd((uint8_t)(0xB0U + page));             // 设定目标页地址
	ssd1306_write_cmd(0x00U);                               // 列起始低 4 位归 0
	ssd1306_write_cmd(0x10U);                               // 列起始高 4 位归 0
	ssd1306_write_data(&s_fb[page * SSD1306_WIDTH], SSD1306_WIDTH);  // 把该页 128 列像素送给屏幕
}

void ssd1306_refresh(void)                                  // 全屏 8 页完整刷新一遍
{
	uint8_t page;                                           // 页循环变量（C89 块首声明）

	for (page = 0U; page < SSD1306_PAGES; page++)           // 从第 0 页刷到第 7 页
	{
		ssd1306_refresh_page(page);                         // 依次刷新每一页
	}
}
