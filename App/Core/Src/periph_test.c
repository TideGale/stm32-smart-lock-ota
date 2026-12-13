#include "periph_test.h"                                    // 本模块对外验收函数声明
#include "main.h"                                           // 各外设引脚定义与 HAL 总头文件
#include "i2c.h"                                            // hi2c1 句柄（PB6/PB7 接 OLED）
#include "usart.h"                                          // huart3（ESP-01S）与 huart4（AS608）句柄
#include "ota_service.h"                                    // ota_uart_send_str 打印验收结果
#include <stdio.h>                                          // snprintf 拼装调试字符串
#include <string.h>                                         // strlen / memset

#define ESP_RX_BUF_SIZE     512U                            // ESP-01S 回包环形缓冲长度
#define OLED_I2C_ADDR       0x78U                           // SSD1306 7 位地址 0x3C 左移 1 位后的 HAL 8 位地址
#define KEYPAD_ROWS         4U                              // 4x4 矩阵键盘行数（输出扫描脚）
#define KEYPAD_COLS         4U                              // 4x4 矩阵键盘列数（上拉输入读脚）
#define KEYPAD_SCAN_MS      15U                             // 每隔 15ms 扫一次键盘，兼顾手感与消抖

static uint8_t s_esp_rx_buf[ESP_RX_BUF_SIZE];               // ESP-01S 串口接收环形缓冲区
static volatile uint16_t s_esp_head = 0U;                   // USART3 中断往里放字节的写指针
static volatile uint16_t s_esp_tail = 0U;                   // 主流程从中取字节的读指针
static uint8_t s_esp_rx_byte = 0U;                          // HAL USART3 单字节中断接收变量

static GPIO_TypeDef *const s_row_port[KEYPAD_ROWS] =        // 4 根行扫描脚所在端口（按实物排线 8~5 脚倒序映射为第 0~3 行）
{
	KEY_R3_GPIO_Port, KEY_R2_GPIO_Port, KEY_R1_GPIO_Port, KEY_R0_GPIO_Port  // 行 0=PB0(R3), 行 1=PB1(R2), 行 2=PB3(R1), 行 3=PA11(R0)
};

static const uint16_t s_row_pin[KEYPAD_ROWS] =              // 4 根行扫描脚对应的引脚号
{
	KEY_R3_Pin, KEY_R2_Pin, KEY_R1_Pin, KEY_R0_Pin          // PB0 / PB1 / PB3 / PA11
};

static GPIO_TypeDef *const s_col_port[KEYPAD_COLS] =        // 4 根列回读脚所在端口（按实物排线 1~4 脚倒序映射为第 0~3 列）
{
	KEY_C3_GPIO_Port, KEY_C2_GPIO_Port, KEY_C1_GPIO_Port, KEY_C0_GPIO_Port  // 列 0=PB5(C3), 列 1=PA12(C2), 列 2=PB9(C1), 列 3=PC4(C0)
};

static const uint16_t s_col_pin[KEYPAD_COLS] =              // 4 根列回读脚对应的引脚号
{
	KEY_C3_Pin, KEY_C2_Pin, KEY_C1_Pin, KEY_C0_Pin          // PB5 / PA12 / PB9 / PC4（均需上拉输入）
};

static const char s_keymap[KEYPAD_ROWS][KEYPAD_COLS] =      // 对齐电脑数字小键盘排布的 4x4 按键映射表
{
	{'7', '8', '9', '/'},                                   // 第 0 行（0,0 为 '7'）
	{'4', '5', '6', '*'},                                   // 第 1 行
	{'1', '2', '3', '-'},                                   // 第 2 行
	{'N', '0', '.', '+'}                                    // 第 3 行（'N' 对应 Num Lock，3,3 为 '+'）
};

static void esp_rx_clear(void)                              // 清空 ESP-01S 接收环形缓冲
{
	s_esp_head = 0U;                                        // 写指针复位
	s_esp_tail = 0U;                                        // 读指针复位
}

static int esp_rx_getc(uint8_t *ch)                         // 从 ESP-01S 缓冲取 1 字节（取到返回 1，空返回 0）
{
	if (s_esp_tail == s_esp_head)                           // 头尾相等说明里面没东西
	{
		return 0;                                           // 返回无数据
	}

	*ch = s_esp_rx_buf[s_esp_tail];                         // 取出队尾字节
	s_esp_tail = (uint16_t)((s_esp_tail + 1U) % ESP_RX_BUF_SIZE);  // 读指针前进 1 格并回绕
	return 1;                                               // 返回取到字节
}

void periph_esp_init(void)                                  // 拉高 Wi-Fi 使能脚并开启 USART3 中断接收
{
	esp_rx_clear();                                         // 先清干净缓冲
	HAL_GPIO_WritePin(WIFI_EN_GPIO_Port, WIFI_EN_Pin, GPIO_PIN_SET);  // PC7 给高电平让 ESP-01S 的 EN 脚工作
	HAL_NVIC_SetPriority(USART3_IRQn, 6U, 0U);              // 抢占优先级设为 6（必须 >= FreeRTOS 的 MAX_SYSCALL 阈值 5）
	HAL_NVIC_EnableIRQ(USART3_IRQn);                        // 使能 USART3 全局中断
	HAL_UART_Receive_IT(&huart3, &s_esp_rx_byte, 1U);       // 挂上 USART3 第一字节中断接收
}

void periph_esp_rx_isr(void)                                // USART3 收完 1 字节时由中断回调进来
{
	uint16_t next = (uint16_t)((s_esp_head + 1U) % ESP_RX_BUF_SIZE);  // 算下一个写位置

	if (next != s_esp_tail)                                 // 缓冲没满才塞进去
	{
		s_esp_rx_buf[s_esp_head] = s_esp_rx_byte;           // 保存刚收到的 1 字节
		s_esp_head = next;                                  // 更新写指针
	}

	HAL_UART_Receive_IT(&huart3, &s_esp_rx_byte, 1U);       // 立刻重新挂单字节接收不断流
}

void periph_esp_err_isr(void)                               // USART3 出错时清标志并恢复接收
{
	__HAL_UART_CLEAR_OREFLAG(&huart3);                      // 清溢出错误标志
	__HAL_UART_CLEAR_FEFLAG(&huart3);                       // 清帧错误标志
	__HAL_UART_CLEAR_NEFLAG(&huart3);                       // 清噪声错误标志
	HAL_UART_Receive_IT(&huart3, &s_esp_rx_byte, 1U);       // 重新开启中断接收
}

static uint16_t esp_send_and_dump(const char *cmd, uint32_t wait_ms)  // 给 ESP-01S 发一条 AT 命令并在指定毫秒内打印收到的回复
{
	char line[192];                                         // 拼接回显文本缓冲
	uint16_t idx = 0U;                                      // 当前已攒字节数
	uint8_t ch = 0U;                                        // 从环形缓冲拿出的单字节
	uint32_t start;                                         // 发送完毕后的起始等待时刻

	esp_rx_clear();                                         // 发命令前清空旧回包，避免串台
	HAL_UART_Transmit(&huart3, (uint8_t *)cmd, (uint16_t)strlen(cmd), 100U);  // 通过 USART3 把 AT 字符串发给模组

	start = HAL_GetTick();                                  // 记下开始死等回包的时间点
	while ((HAL_GetTick() - start) < wait_ms)               // 在规定窗口内把能收到的回包全捞出来
	{
		while (esp_rx_getc(&ch) != 0)                       // 只要环形缓冲里有新字节就取出来
		{
			if (idx < (sizeof(line) - 1U))                  // 没装满缓冲才往里塞，留 1 字节给结束符
			{
				line[idx] = (char)ch;                       // 存入显示缓冲
				idx++;                                      // 长度加 1
			}
		}
	}

	line[idx] = '\0';                                       // 补上 C 字符串结束符
	if (idx > 0U)                                           // 确实收到模组回复了
	{
		ota_uart_send_str("[ESP] rx:\r\n");                 // 打印前缀提示
		ota_uart_send_str(line);                            // 把 ESP-01S 原话转打到调试串口
		ota_uart_send_str("\r\n");                          // 补换行方便阅读
	}

	return idx;                                             // 返回一共收到了几个字节
}

void periph_esp_test(void)                                  // 测试 ESP-01S 的 AT 响应与固件版本查询
{
	uint16_t n1;                                            // 发 AT 收到的字节数
	uint16_t n2;                                            // 发 AT+GMR 收到的字节数

	ota_uart_send_str("[ESP] testing AT & AT+GMR...\r\n");  // 打印开始测试提示
	n1 = esp_send_and_dump("AT\r\n", 300U);                 // 发最基本的 AT 测试命令，等 300ms
	n2 = esp_send_and_dump("AT+GMR\r\n", 400U);             // 发 AT+GMR 查模组版本，等 400ms

	if ((n1 == 0U) && (n2 == 0U))                           // 两条指令都没等到任何回复
	{
		ota_uart_send_str("[ESP] no reply, check J5 jumper TX/RX & 3.3V-WIFI\r\n");  // 提示检查 J5 杜邦线线序与 Wi-Fi 供电
	}
}

static HAL_StatusTypeDef oled_write_cmd(uint8_t cmd)        // 给 SSD1306 OLED 写 1 个控制命令字节
{
	uint8_t buf[2];                                         // 2 字节 I2C 载荷：[控制字节, 命令码]

	buf[0] = 0x00U;                                         // 0x00 表示后面这字节是控制命令而不是显存像素
	buf[1] = cmd;                                           // 要发的指令字节
	return HAL_I2C_Master_Transmit(&hi2c1, OLED_I2C_ADDR, buf, 2U, 50U);  // 阻塞发送到 I2C1
}

void periph_oled_test(void)                                 // 探测 OLED（0x3C），初始化后画一圈带棋盘格的测试图
{
	static const uint8_t init_cmds[] =                      // SSD1306 128x64 标准开屏配置序列
	{
		0xAEU, 0xD5U, 0x80U, 0xA8U, 0x3FU, 0xD3U, 0x00U,    // 关显示、设时钟分频、64 行复用、显示偏移 0
		0x40U, 0x8DU, 0x14U, 0x20U, 0x02U, 0xA1U, 0xC8U,    // 起始行 0、开内部升压电荷泵、页寻址、左右/上下正常扫描
		0xDAU, 0x12U, 0x81U, 0xCFU, 0xD9U, 0xF1U, 0xDBU,    // COM 引脚硬件配置、高对比度、预充电周期、VCOMH 电平
		0x40U, 0xA4U, 0xA6U, 0xAFU                          // 正常显存显示、非反显、点亮屏幕
	};
	uint8_t row_buf[129];                                   // 1 字节数据标志(0x40) + 128 列像素数据
	uint16_t i;                                             // 初始化命令与列像素下标
	uint8_t page;                                           // SSD1306 的 8 个页（每页高 8 像素，共 64 行）

	if (HAL_I2C_IsDeviceReady(&hi2c1, OLED_I2C_ADDR, 3U, 50U) != HAL_OK)  // 先握手 3 次看看总线上有没有 0x3C 屏幕
	{
		ota_uart_send_str("[OLED] 0x3C not found\r\n");     // 没检测到屏幕（检查 J3 接线或上拉）
		return;                                             // 直接退出
	}

	for (i = 0U; i < (uint16_t)(sizeof(init_cmds)); i++)    // 逐条发送开屏初始化命令
	{
		if (oled_write_cmd(init_cmds[i]) != HAL_OK)         // 中途 I2C 传输失败
		{
			ota_uart_send_str("[OLED] init write fail\r\n");  // 打印初始化失败
			return;                                         // 退出
		}
	}

	row_buf[0] = 0x40U;                                     // 0x40 告诉 SSD1306 后面的 128 字节全是显存像素
	for (page = 0U; page < 8U; page++)                      // 依次刷满 8 页显存
	{
		oled_write_cmd((uint8_t)(0xB0U + page));            // 选中第 page 页
		oled_write_cmd(0x00U);                              // 列地址低 4 位归 0
		oled_write_cmd(0x10U);                              // 列地址高 4 位归 0

		for (i = 0U; i < 128U; i++)                         // 生成本页 128 列测试花纹：外框全亮 + 内部交错棋盘格
		{
			uint8_t val = ((page & 1U) == ((i >> 3) & 1U)) ? 0x55U : 0xAAU;  // 每 8 列交替点阵测试像素均匀度

			if ((i == 0U) || (i == 127U))                   // 最左第 0 列和最右第 127 列画竖边框
			{
				val = 0xFFU;                                // 整列 8 个像素全点亮
			}
			else if (page == 0U)                            // 第 0 页最顶上第 1 行画上边框
			{
				val |= 0x01U;                               // 点亮 bit0
			}
			else if (page == 7U)                            // 第 7 页最底下第 64 行画下边框
			{
				val |= 0x80U;                               // 点亮 bit7
			}

			row_buf[i + 1U] = val;                          // 填进发送缓冲对应列
		}

		HAL_I2C_Master_Transmit(&hi2c1, OLED_I2C_ADDR, row_buf, 129U, 100U);  // 一口气把整页 128 列像素传给屏幕
	}

	ota_uart_send_str("[OLED] 0x3C OK, pattern drawn\r\n");  // 打印屏幕刷图成功
}

void periph_as608_test(void)                                // 通过 UART4（57600）向 AS608 发默认密码握手包验证通讯
{
	static const uint8_t vfy_pwd_cmd[16] =                  // AS608 标准 VfyPwd(默认密码 0x00000000) 请求包
	{
		0xEFU, 0x01U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x01U, 0x00U,  // 包头 0xEF01 + 默认地址 0xFFFFFFFF + 命令包标识 0x01
		0x07U, 0x13U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x1BU   // 长度 7 + 指令 0x13 + 4 字节密码 0 + 校验和 0x001B
	};
	uint8_t rx[16];                                         // 接回 12 字节应答包
	char msg[96];                                           // 串口日志拼接缓冲
	uint32_t touch;                                         // 当前指纹头触摸脚 PC8 的状态
	HAL_StatusTypeDef st;                                   // HAL 串口接收返回状态
	volatile uint32_t dummy;                                // 排空 DR 寄存器用的哑元变量

	// 开测前先把 UART4 里上电残留的杂字节和溢出标志清干净
	__HAL_UART_CLEAR_OREFLAG(&huart4);                      // 清溢出错误标志
	while (__HAL_UART_GET_FLAG(&huart4, UART_FLAG_RXNE) != RESET)  // 只要接收寄存器还有残留字节就读走丢弃
	{
		dummy = huart4.Instance->DR;                        // 读 DR 自动清 RXNE
		(void)dummy;                                        // 屏蔽未用变量警告
	}

	memset(rx, 0, sizeof(rx));                              // 清空接收数组
	touch = (uint32_t)HAL_GPIO_ReadPin(FP_TOUCH_GPIO_Port, FP_TOUCH_Pin);  // 顺便看一眼触摸唤醒脚 PC8 当前是不是高

	if (HAL_UART_Transmit(&huart4, (uint8_t *)vfy_pwd_cmd, 16U, 100U) != HAL_OK)  // 发送 16 字节握手指令
	{
		ota_uart_send_str("[AS608] tx fail\r\n");           // 发送就失败了
		return;                                             // 直接退出
	}

	st = HAL_UART_Receive(&huart4, rx, 12U, 300U);          // 阻塞等 12 字节确认包（300ms 超时）
	if (st != HAL_OK)                                       // 没等齐 12 字节超时了
	{
		snprintf(msg, sizeof(msg), "[AS608] rx timeout (touch=%lu)\r\n", (unsigned long)touch);  // 报超时并带上触摸脚电平
		ota_uart_send_str(msg);                             // 打印超时提示
		return;                                             // 退出
	}

	if ((rx[0] == 0xEFU) && (rx[1] == 0x01U) && (rx[9] == 0x00U))  // 包头对且确认码 rx[9]==0x00 表示握手完美通过
	{
		snprintf(msg, sizeof(msg), "[AS608] handshake OK (touch=%lu)\r\n", (unsigned long)touch);  // 拼成功日志
		ota_uart_send_str(msg);                             // 打印握手成功
	}
	else                                                    // 收到回包但包头或确认码不对
	{
		snprintf(msg, sizeof(msg),                          // 打印包头和错误码方便定位
			"[AS608] bad ack hdr=%02X%02X code=0x%02X\r\n",
			(unsigned int)rx[0],
			(unsigned int)rx[1],
			(unsigned int)rx[9]);
		ota_uart_send_str(msg);                             // 输出报错信息
	}
}

static char keypad_scan_raw(uint8_t *out_r, uint8_t *out_c)  // 逐行拉低扫描一次 4x4 矩阵键盘，返回原始按键和坐标
{
	uint8_t r;                                              // 当前正在拉低测试的行号（0~3）
	uint8_t c;                                              // 当前正在读取的列号（0~3）
	uint8_t k;                                              // 拉低后留给线电容建立稳态的短延时计数

	for (r = 0U; r < KEYPAD_ROWS; r++)                      // 依次把 4 行中的某一行拉低
	{
		HAL_GPIO_WritePin(s_row_port[r], s_row_pin[r], GPIO_PIN_RESET);  // 当前行输出低电平，其余行保持高电平
		for (k = 0U; k < 40U; k++)                          // 168MHz 下空跑几十个周期等排线电压稳定
		{
			__NOP();                                        // 空指令防编译器优化掉等待
		}

		for (c = 0U; c < KEYPAD_COLS; c++)                  // 逐列读取上拉输入口线电平
		{
			if (HAL_GPIO_ReadPin(s_col_port[c], s_col_pin[c]) == GPIO_PIN_RESET)  // 哪一列被按键拉低说明 (r, c) 按下了
			{
				HAL_GPIO_WritePin(s_row_port[r], s_row_pin[r], GPIO_PIN_SET);  // 查到立刻把这一行恢复高电平
				*out_r = r;                                 // 回填行号
				*out_c = c;                                 // 回填列号
				return s_keymap[r][c];                      // 返回映射好的键字符
			}
		}

		HAL_GPIO_WritePin(s_row_port[r], s_row_pin[r], GPIO_PIN_SET);  // 扫完这一行恢复高电平，再扫下一行
	}

	return 0;                                               // 四行四列都没按，返回 0
}

char periph_keypad_poll(uint8_t *out_r, uint8_t *out_c)     // 每 15ms 扫一次键盘并做两次一致消抖，只吐一次按下事件
{
	static uint32_t s_last_scan = 0U;                       // 上回扫描的毫秒时刻
	static char s_prev_raw = 0;                             // 上一次扫出来的原始键字符
	static char s_stable = 0;                               // 已经上报过的稳定按键，松手前不重复连发
	static uint8_t s_cnt = 0U;                              // 连续扫出同一个键的次数
	uint32_t now = HAL_GetTick();                           // 当前系统毫秒时间戳
	uint8_t r = 0U;                                         // 本次扫出的临时行号
	uint8_t c = 0U;                                         // 本次扫出的临时列号
	char raw;                                               // 本次扫出的原始键字符

	if ((now - s_last_scan) < KEYPAD_SCAN_MS)               // 还没到 15ms 扫描周期直接跳过
	{
		return 0;                                           // 不算新按键
	}
	s_last_scan = now;                                      // 刷新上次扫描时刻

	raw = keypad_scan_raw(&r, &c);                          // 做一次原始矩阵扫描
	if (raw == 0)                                           // 这轮没检测到任何按键按下（全松手了）
	{
		s_prev_raw = 0;                                     // 清空消抖状态等待下一次按下
		s_stable = 0;                                       // 允许同一个键下次重新触发
		s_cnt = 0U;                                         // 连续计数清零
		return 0;                                           // 返回无按键
	}

	if (raw == s_prev_raw)                                  // 和 15ms 前扫出来的键一模一样
	{
		if (s_cnt < 2U)                                     // 最多记到 2 次（30ms 消抖足够稳）
		{
			s_cnt++;                                        // 稳定次数加 1
		}
		if ((s_cnt == 2U) && (s_stable != raw))             // 连续两次相同且这次还没上报过
		{
			s_stable = raw;                                 // 锁存本次已上报按键，按住不放不会狂刷
			*out_r = r;                                     // 回填最终行号
			*out_c = c;                                     // 回填最终列号
			return raw;                                     // 上报这次有效按键字符
		}
	}
	else                                                    // 和上次键不同（刚按下瞬间或换键）
	{
		s_prev_raw = raw;                                   // 记下新原始键值
		s_cnt = 1U;                                         // 连续计数重置为 1
	}

	return 0;                                               // 还在消抖或持续按住没松手，返回 0
}

void periph_print_sensors(void)                             // 一键打印门磁、指纹触摸、强制 OTA 与 Wi-Fi 使能脚实时电平
{
	char msg[128];                                          // 日志拼接缓冲
	uint32_t door = (uint32_t)HAL_GPIO_ReadPin(DOOR_SENSOR_GPIO_Port, DOOR_SENSOR_Pin);  // 读门磁开关 PC6
	uint32_t fp = (uint32_t)HAL_GPIO_ReadPin(FP_TOUCH_GPIO_Port, FP_TOUCH_Pin);  // 读指纹触摸唤醒 PC8
	uint32_t force_ota = (uint32_t)HAL_GPIO_ReadPin(FORCE_OTA_GPIO_Port, FORCE_OTA_Pin);  // 读 H1 跳线 PD8
	uint32_t wifi_en = (uint32_t)HAL_GPIO_ReadPin(WIFI_EN_GPIO_Port, WIFI_EN_Pin);  // 读 Wi-Fi 使能脚 PC7

	snprintf(msg, sizeof(msg),                              // 拼成一行状态报告
		"[SENS] door(PC6)=%lu fp_touch(PC8)=%lu force_ota(PD8)=%lu wifi_en(PC7)=%lu\r\n",
		(unsigned long)door,
		(unsigned long)fp,
		(unsigned long)force_ota,
		(unsigned long)wifi_en);
	ota_uart_send_str(msg);                                 // 发到串口显示
}
