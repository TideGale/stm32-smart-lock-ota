#include "esp8266.h"                                        // 本模块状态宏与接口声明
#include "usart.h"                                          // CubeMX 已初始化好的 huart3 句柄（115200）
#include "lock.h"                                           // lock_request / lock_close 互斥开锁与提前落锁
#include "ota_service.h"                                    // ota_uart_send_str 串口日志输出
#include "FreeRTOS.h"                                       // FreeRTOS 内核定义
#include "task.h"                                           // vTaskDelay / xTaskCreate
#include <stdio.h>                                          // snprintf 格式化字符串
#include <string.h>                                         // strlen / memcpy / memmove / memcmp / strstr

#define WIFI_SSID           "Xiaomi 14 Pro"                 // 手机 2.4GHz 热点名称
#define WIFI_PASS           "88888888"                      // 手机热点密码

#define MQTT_PORT           1883U                           // 公共 MQTT 明文 TCP 端口
#define MQTT_CLIENT_ID      "stm32lock20"                   // 本机 2.0 客户端唯一标识
#define TOPIC_CMD           "lock/cmd"                      // 下行控制主题（手机发 open/close）
#define TOPIC_STATE         "lock/state"                    // 上行状态主题（门锁上报 online/open/close）

#define ESP_RX_SIZE         512U                            // USART3 中断接收环形缓冲长度
#define MQTT_PING_MS        30000U                          // MQTT 心跳保活周期 30 秒

static const char *const s_brokers[] =                      // 公共 MQTT 服务器候选表，连不上自动切换下一个
{
	"broker.hivemq.com",                                    // 首选 HiveMQ 公共服务器
	"test.mosquitto.org",                                   // 备选 Mosquitto 公共服务器
	"broker.emqx.io"                                        // 备选 EMQX 公共服务器
};

#define BROKER_NUM          (sizeof(s_brokers) / sizeof(s_brokers[0]))  // 候选服务器总数

volatile uint8_t g_esp_state = ESP_ST_OFF;                  // 开机默认离线，随连网阶段更新

static volatile uint8_t s_rx_buf[ESP_RX_SIZE];              // USART3 中断写入的环形接收缓冲
static volatile uint16_t s_rx_head = 0U;                    // 中断写指针
static volatile uint16_t s_rx_tail = 0U;                    // 任务读指针
static uint8_t s_rx_byte = 0U;                              // HAL 单字节中断接收变量

static char s_ipd[256];                                     // TCP 粘包/拆包拼帧缓存（切出 +IPD,<len>:）
static uint16_t s_ipd_len = 0U;                             // 当前 +IPD 缓存已攒字节数
static uint8_t s_mqtt_buf[192];                             // MQTT 控制报文发送拼装缓冲

static volatile uint8_t s_broker_idx = 0U;                  // 当前连上的 Broker 下标
static volatile uint8_t s_req_status = 0U;                  // 串口 E 命令状态查询请求标志
static volatile uint8_t s_pub_pending = 0U;                 // 待上报状态标志（仅由 vEspTask 消费）
static char s_pub_msg[48];                                  // 待发布的纯文本状态载荷

static void esp_flush(void)                                 // 清空串口接收环形缓冲里残留旧数据
{
	s_rx_tail = s_rx_head;                                  // 读写指针重合即视为清空
}

static void esp_send(const char *s)                         // 通过 USART3 发送 AT 文本指令
{
	HAL_UART_Transmit(&huart3, (uint8_t *)s, (uint16_t)strlen(s), 500U);  // 阻塞等指令发出
}

void esp_rx_isr(void)                                       // USART3 收完 1 字节中断处理：入队并续挂接收
{
	uint16_t next = (uint16_t)((s_rx_head + 1U) % ESP_RX_SIZE);  // 算下一个写位置

	if (next != s_rx_tail)                                  // 没满就存入（满了丢新字节防踩旧数据）
	{
		s_rx_buf[s_rx_head] = s_rx_byte;                    // 保存刚收到的字节
		s_rx_head = next;                                   // 写指针前进
	}

	HAL_UART_Receive_IT(&huart3, &s_rx_byte, 1U);           // 立刻续挂单字节中断接收不断流
}

void esp_err_isr(void)                                      // USART3 硬件出错中断处理：清标志并恢复接收
{
	__HAL_UART_CLEAR_OREFLAG(&huart3);                      // 清溢出错误标志
	__HAL_UART_CLEAR_FEFLAG(&huart3);                       // 清帧错误标志
	__HAL_UART_CLEAR_NEFLAG(&huart3);                       // 清噪声错误标志
	HAL_UART_Receive_IT(&huart3, &s_rx_byte, 1U);           // 重新挂起单字节中断接收
}

static uint16_t esp_drain(char *buf, uint16_t max, uint32_t ms)  // 在 ms 毫秒内从环形缓冲取回包（空闲时出让 CPU）
{
	uint16_t n = 0U;                                        // 已读取字节数
	uint32_t start = HAL_GetTick();                         // 记录起始等待时刻

	while (((HAL_GetTick() - start) < ms) && (n < (max - 1U)))  // 超时窗口内循环搬运
	{
		if (s_rx_tail != s_rx_head)                         // 缓冲里有新字节就一次捞空
		{
			while ((s_rx_tail != s_rx_head) && (n < (max - 1U)))  // 连续取完当前队列已有字节
			{
				buf[n++] = (char)s_rx_buf[s_rx_tail];       // 取出 1 字节
				s_rx_tail = (uint16_t)((s_rx_tail + 1U) % ESP_RX_SIZE);  // 读指针前移并回绕
			}
		}
		else                                                // 暂时没收到新字节
		{
			vTaskDelay(pdMS_TO_TICKS(5U));                  // 让出 CPU 5ms 给 OLED、键盘和指纹任务
		}
	}

	buf[n] = '\0';                                          // 补字符串结束符方便 strstr 搜索
	return n;                                               // 返回读取长度
}

static void esp_print_raw(const char *buf, uint16_t n)      // 格式化打印原始回显，把控制符转成可读字符
{
	char line[208];                                         // 日志拼接缓冲
	uint16_t pos = 0U;                                      // 当前输出缓冲偏移
	uint16_t i;                                             // 输入下标
	char c;                                                 // 当前字符

	pos = (uint16_t)snprintf(line, sizeof(line), "[ESP] << ");  // 先写前缀
	for (i = 0U; (i < n) && (pos < (sizeof(line) - 4U)); i++)   // 逐字节转义塞进同一行
	{
		c = buf[i];                                         // 取原始字节
		if (c == '\r')                                      // 回车换成空格
		{
			line[pos++] = ' ';                              // 填空格
		}
		else if (c == '\n')                                 // 换行换成竖线分隔
		{
			line[pos++] = '|';                              // 填竖线
		}
		else if ((c >= ' ') && (c <= '~'))                  // 可见 ASCII 原样显示
		{
			line[pos++] = c;                                // 填原字符
		}
		else                                                // 其余不可见字符换成点
		{
			line[pos++] = '.';                              // 填点号
		}
	}

	line[pos++] = '\r';                                     // 补回车
	line[pos++] = '\n';                                     // 补换行
	line[pos] = '\0';                                       // 字符串封尾
	ota_uart_send_str(line);                                // 发往调试串口
}

static uint8_t esp_at(const char *cmd, uint32_t timeout_ms) // 发一条 AT 指令并在超时内分片收全，判 OK/ERROR
{
	char buf[192];                                          // AT 应答拼接缓冲
	char log[96];                                           // 调试日志缓冲
	uint16_t n;                                             // 单次分片读到长度
	uint16_t total = 0U;                                    // 累计收到长度
	uint32_t start;                                         // 起始时刻

	esp_flush();                                            // 发指令前清掉历史残余回包
	snprintf(log, sizeof(log), "[ESP] >> %s", cmd);         // 打出即将发送的指令
	ota_uart_send_str(log);                                 // 输出发送提示
	esp_send(cmd);                                          // 经 USART3 发给模组

	start = HAL_GetTick();                                  // 记下发送完成时间点
	buf[0] = '\0';                                          // 缓冲置空串

	// 每 50ms 查一次，看到 OK 或 ERROR 就立刻返回，不等满超时，避免拖断 TCP 连接
	while (((HAL_GetTick() - start) < timeout_ms) && (total < (sizeof(buf) - 1U)))
	{
		n = esp_drain(&buf[total], (uint16_t)(sizeof(buf) - 1U - total), 50U);  // 小窗口取字节
		total = (uint16_t)(total + n);                      // 累加收到长度
		buf[total] = '\0';                                  // 封尾便于搜索

		if ((strstr(buf, "OK") != NULL) ||
			(strstr(buf, "ERROR") != NULL) ||
			(strstr(buf, "FAIL") != NULL))                  // 出现明确结果立刻结束等待
		{
			break;                                          // 提前跳出
		}
	}

	if (total == 0U)                                        // 模组完全哑巴没吐任何字节
	{
		ota_uart_send_str("[ESP] << (nothing)\r\n");        // 提示无应答
		return 0U;                                          // 返回失败
	}

	if ((strstr(buf, "ERROR") != NULL) || (strstr(buf, "FAIL") != NULL))  // 报错或连网失败时打印原始回显方便定位
	{
		esp_print_raw(buf, total);                          // 打印原始回显
	}

	return (strstr(buf, "OK") != NULL) ? 1U : 0U;           // 看到 OK 才算成功
}

static uint8_t mqtt_parse(const uint8_t *p, uint16_t n)     // 解析一个完整的 MQTT 下行报文，返回 1=open 2=close
{
	uint8_t type;                                           // 报文高 4 位控制类型
	uint16_t i;                                             // 报文遍历偏移
	uint16_t tlen;                                          // PUBLISH 主题长度
	uint16_t plen;                                          // PUBLISH 载荷长度
	uint16_t k;                                             // 打印载荷循环下标
	uint16_t pos;                                           // 日志缓冲写入偏移
	char line[160];                                         // 串口日志拼接缓冲
	uint8_t c;                                              // 载荷单字节

	if (n < 2U)                                             // 报文至少有 2 字节固定头
	{
		return 0U;                                          // 忽略残包
	}

	type = (uint8_t)(p[0] & 0xF0U);                         // 提取报文类型高 4 位
	if (type == 0x20U)                                      // CONNACK 连接应答
	{
		snprintf(line, sizeof(line), "[MQTT] connack rc=%u\r\n",
			(unsigned int)((n >= 4U) ? p[3] : 0xFFU));      // 打印返回码（0 表示连接接受）
		ota_uart_send_str(line);                            // 输出日志
		return 0U;                                          // 无控制动作
	}

	if (type == 0x90U)                                      // SUBACK 订阅确认
	{
		ota_uart_send_str("[MQTT] suback\r\n");             // 打印订阅确认成功
		return 0U;                                          // 无控制动作
	}

	if (type == 0xD0U)                                      // PINGRESP 心跳应答
	{
		return 0U;                                          // 静默消化心跳回复
	}

	if (type != 0x30U)                                      // 非 PUBLISH 报文只记一下类型号
	{
		snprintf(line, sizeof(line), "[MQTT] pkt type 0x%02X\r\n", (unsigned int)p[0]);
		ota_uart_send_str(line);                            // 打印未知类型
		return 0U;                                          // 返回无动作
	}

	// 跳过固定头：1 字节报文类型 + 1~4 字节变长剩余长度
	i = 1U;                                                 // 从剩余长度首字节开始
	while ((i < n) && ((p[i] & 0x80U) != 0U))               // 最高位为 1 说明长度还没结束
	{
		i++;                                                // 跳过后续长度字节
	}
	i++;                                                    // 跳过最高位为 0 的最后一个长度字节

	if ((uint16_t)(i + 2U) > n)                             // 连 2 字节主题长度都不够
	{
		return 0U;                                          // 残包退出
	}

	tlen = (uint16_t)(((uint16_t)p[i] << 8) | p[i + 1U]);   // 大端解析主题长度
	i = (uint16_t)(i + 2U + tlen);                          // 跳过主题名直达载荷起点
	if (i > n)                                              // 长度越界保护
	{
		return 0U;                                          // 退出
	}

	// QoS1/QoS2 报文在主题和载荷之间多 2 字节 PacketId，如低 2 位非 0 则跳过
	if ((p[0] & 0x06U) != 0U)                               // 判断 PUBLISH QoS 级别
	{
		if ((uint16_t)(i + 2U) > n)                         // 保护剩余长度
		{
			return 0U;                                      // 退出
		}
		i = (uint16_t)(i + 2U);                             // 跳过 2 字节报文标识符
	}

	plen = (uint16_t)(n - i);                               // 计算实际消息体长度
	pos = (uint16_t)snprintf(line, sizeof(line), "[MQTT] payload %u: ", (unsigned int)plen);
	for (k = 0U; (k < plen) && (pos < (sizeof(line) - 4U)); k++)
	{
		c = p[i + k];                                       // 取出载荷字节
		line[pos++] = ((c >= ' ') && (c <= '~')) ? (char)c : '.';  // 不可见字符替换为点
	}
	line[pos++] = '\r';                                     // 补回车
	line[pos++] = '\n';                                     // 补换行
	line[pos] = '\0';                                       // 封尾
	ota_uart_send_str(line);                                // 打印收到的远程消息内容

	if ((plen >= 4U) && (memcmp(&p[i], "open", 4U) == 0))   // 匹配到远程开锁指令
	{
		return 1U;                                          // 返回开锁动作码
	}

	if ((plen >= 5U) && (memcmp(&p[i], "close", 5U) == 0))  // 匹配到远程关锁指令
	{
		return 2U;                                          // 返回关锁动作码
	}

	return 0U;                                              // 其他内容不触发动作
}

static uint8_t mqtt_feed(const char *data, uint16_t n)      // 把收到的串流接进缓存并按 +IPD,<len>: 切出完整报文
{
	uint8_t result = 0U;                                    // 本轮切出来的控制动作（1=open, 2=close）

	if ((uint16_t)(s_ipd_len + n) > sizeof(s_ipd))          // 缓存将要溢出则丢掉旧残余从头收
	{
		s_ipd_len = 0U;                                     // 复位长度
	}

	memcpy(&s_ipd[s_ipd_len], data, n);                     // 拼接到流缓存尾部
	s_ipd_len = (uint16_t)(s_ipd_len + n);                  // 更新总长度
	s_ipd[s_ipd_len] = '\0';                                // 封尾给 strstr 查找帧头用

	for (;;)
	{
		char *hdr;                                          // 查找到的 +IPD, 帧头指针
		uint16_t skip;                                      // 帧头前要丢弃的杂字节数
		uint16_t pos;                                       // 解析十进制长度的偏移
		uint32_t len = 0U;                                  // 解析出的 IPD 载荷总长
		uint8_t r;                                          // 单帧 MQTT 解析结果
		uint16_t used;                                      // 本帧消耗的总字节数

		hdr = strstr(s_ipd, "+IPD,");                       // 搜索 ESP 模块加上的 TCP 帧头
		if (hdr == NULL)                                    // 没找到帧头
		{
			// 最多保留末尾 8 字节，防止跨两次接收把 "+IPD," 劈成两半
			if (s_ipd_len > 8U)
			{
				memmove(s_ipd, &s_ipd[s_ipd_len - 8U], 8U); // 挪到缓存头部
				s_ipd_len = 8U;                             // 长度记为 8
				s_ipd[s_ipd_len] = '\0';                    // 封尾
			}
			break;                                          // 等下一轮数据到来
		}

		skip = (uint16_t)(hdr - s_ipd);                     // 计算帧头前垃圾文本长度
		if (skip > 0U)                                      // 存在前导杂质
		{
			memmove(s_ipd, hdr, (uint16_t)(s_ipd_len - skip));  // 帧头对齐到下标 0
			s_ipd_len = (uint16_t)(s_ipd_len - skip);       // 更新缓存有效长
			s_ipd[s_ipd_len] = '\0';                        // 封尾
		}

		pos = 5U;                                           // 跳过 "+IPD," 5 个字符
		while ((pos < s_ipd_len) && (s_ipd[pos] >= '0') && (s_ipd[pos] <= '9'))
		{
			len = (len * 10U) + (uint32_t)(s_ipd[pos] - '0');  // 十进制累加长度
			pos++;                                          // 下移一位
		}

		if ((pos >= s_ipd_len) || (s_ipd[pos] != ':'))      // 长度还没收完或者没看到冒号
		{
			break;                                          // 等后续字节齐了再拆
		}
		pos++;                                              // 跳过冒号指向二进制 MQTT 载荷首字节

		if ((uint32_t)s_ipd_len < ((uint32_t)pos + len))    // 这一包字节还没到齐
		{
			break;                                          // 继续等下轮补齐
		}

		r = mqtt_parse((const uint8_t *)&s_ipd[pos], (uint16_t)len);  // 按 MQTT 协议拆这帧报文
		if (r != 0U)                                        // 命中了开锁或关锁命令
		{
			result = r;                                     // 记下动作码
		}

		used = (uint16_t)(pos + (uint16_t)len);             // 本帧耗尽的长度
		memmove(s_ipd, &s_ipd[used], (uint16_t)(s_ipd_len - used));  // 剩下粘包数据挪回开头
		s_ipd_len = (uint16_t)(s_ipd_len - used);           // 更新剩余长
		s_ipd[s_ipd_len] = '\0';                            // 封尾继续循环拆下一帧
	}

	return result;                                          // 返回拆出的控制指令
}

static uint8_t mqtt_varint(uint8_t *out, uint32_t len)      // MQTT 剩余长度变长编码（每字节 7 位，最高位续传）
{
	uint8_t n = 0U;                                         // 编出来的字节数
	uint8_t b;                                              // 当前字节

	do
	{
		b = (uint8_t)(len % 128U);                          // 取低 7 位
		len /= 128U;                                        // 剩余高位右移 7 位
		if (len > 0U)                                       // 后面还有高位字节
		{
			b |= 0x80U;                                     // 最高位置 1 表示未完
		}
		out[n++] = b;                                       // 存入输出数组
	}
	while (len > 0U);                                       // 直到全部编码完

	return n;                                               // 返回变长编码占用字节数
}

static uint8_t mqtt_send_raw(const uint8_t *data, uint16_t len)  // 走 AT+CIPSEND 发送二进制 MQTT 报文，成功返回 1
{
	char cmd[32];                                           // AT+CIPSEND 命令缓冲
	char buf[128];                                          // 等待模块回显缓冲
	char line[192];                                         // 日志拼装缓冲
	uint32_t start;                                         // 计时起点
	uint8_t got_prompt = 0U;                                // 是否等到 '>' 提示符
	uint16_t n;                                             // 每次排空字节数
	uint16_t i;                                             // 搜索 '>' 下标
	uint16_t k;                                             // 十六进制日志打印下标
	uint16_t pos;                                           // 日志缓冲写入位置

	snprintf(cmd, sizeof(cmd), "AT+CIPSEND=%u\r\n", (unsigned int)len);
	esp_flush();                                            // 发准备命令前清干历史接收
	snprintf(line, sizeof(line), "[MQTT] >> CIPSEND %u\r\n", (unsigned int)len);
	ota_uart_send_str(line);                                // 打印本次下发长度
	esp_send(cmd);                                          // 通知 ESP-01S 准备收 len 字节数据

	start = HAL_GetTick();                                  // 开始等 '>' 提示符
	while ((HAL_GetTick() - start) < 3000U)                 // 最多等 3 秒
	{
		n = esp_drain(buf, sizeof(buf), 100U);              // 每 100ms 捞一次模块回显
		for (i = 0U; i < n; i++)                            // 扫描是否收到 '>'
		{
			if (buf[i] == '>')                              // 找到发送就绪符号
			{
				got_prompt = 1U;                            // 置位已就绪标志
				break;                                      // 退出扫描
			}
		}

		if (got_prompt != 0U)                               // 已经拿到 '>' 了
		{
			break;                                          // 立刻停止等待
		}
	}

	if (got_prompt == 0U)                                   // 没等来 '>' 提示符
	{
		ota_uart_send_str("[MQTT] no '>' prompt\r\n");      // 报错退出
		return 0U;                                          // 发送失败
	}

	HAL_UART_Transmit(&huart3, (uint8_t *)data, len, 1000U);  // 直接把二进制 MQTT 报文发给模组

	pos = (uint16_t)snprintf(line, sizeof(line), "[MQTT] tx:");
	for (k = 0U; (k < len) && (pos < (sizeof(line) - 6U)); k++)
	{
		pos = (uint16_t)(pos + (uint16_t)snprintf(&line[pos], sizeof(line) - pos, " %02X", (unsigned int)data[k]));
	}
	line[pos++] = '\r';                                     // 补回车
	line[pos++] = '\n';                                     // 补换行
	line[pos] = '\0';                                       // 封尾
	ota_uart_send_str(line);                                // 打印发出报文的十六进制摘要

	start = HAL_GetTick();                                  // 开始等 SEND OK 结果
	while ((HAL_GetTick() - start) < 5000U)                 // 最多等 5 秒
	{
		n = esp_drain(buf, sizeof(buf), 300U);              // 分片收取模组发射反馈
		if (n == 0U)                                        // 暂时没回音继续等
		{
			continue;                                       // 下一轮
		}

		esp_print_raw(buf, n);                              // 打印模组返回状态

		if (strstr(buf, "SEND OK") != NULL)                 // 模块确认已发出给服务器
		{
			ota_uart_send_str("[MQTT] sent ok\r\n");        // 打印发送完成
			return 1U;                                      // 成功返回
		}

		if ((strstr(buf, "ERROR") != NULL) ||
			(strstr(buf, "SEND FAIL") != NULL) ||
			(strstr(buf, "CLOSED") != NULL))                // 遇到错误或连接被关
		{
			ota_uart_send_str("[MQTT] send fail\r\n");      // 打印发送失败
			return 0U;                                      // 失败返回
		}
	}

	// 发送超时说明模组卡在等满 len 字节，发 +++ 退出半透传并重启模组恢复 AT
	ota_uart_send_str("[MQTT] send timeout, try escape\r\n");
	esp_send("+++");                                        // 发退出透传转义序列
	vTaskDelay(pdMS_TO_TICKS(1200U));                       // 遵守 +++ 前后保护间隔
	esp_flush();                                            // 清缓存
	esp_send("AT+RST\r\n");                                 // 软件复位 ESP-01S
	vTaskDelay(pdMS_TO_TICKS(3000U));                       // 等模组重新启动完毕
	esp_flush();                                            // 清掉上电乱码与启动信息

	return 0U;                                              // 返回发送失败触发重连
}

static uint8_t mqtt_connect(const char *cid)                // 构造并发送 MQTT 3.1.1 CONNECT 登录报文
{
	uint16_t cid_len = (uint16_t)strlen(cid);               // 客户端 ID 长度
	uint16_t i = 0U;                                        // 报文写指针
	uint8_t vh[10];                                         // 10 字节可变报头
	uint8_t vl;                                             // 剩余长度编码占用字节数
	uint32_t remain;                                        // MQTT 剩余长度

	vh[0] = 0x00U; vh[1] = 0x04U;                           // 协议名长度 4
	vh[2] = 'M'; vh[3] = 'Q'; vh[4] = 'T'; vh[5] = 'T';     // 协议名 MQTT
	vh[6] = 0x04U;                                          // 协议级别 4 对应 MQTT 3.1.1
	vh[7] = 0x02U;                                          // 连接标志：CleanSession=1
	vh[8] = 0x00U; vh[9] = 0x3CU;                           // 保活时间 KeepAlive = 60 秒

	remain = (uint32_t)(10U + 2U + cid_len);                // 可变头 + 客户端 ID 长度字段 + ID

	s_mqtt_buf[i++] = 0x10U;                                // 固定头：CONNECT 报文类型
	vl = mqtt_varint(&s_mqtt_buf[i], remain);               // 写入剩余长度
	i = (uint16_t)(i + vl);                                 // 前移
	memcpy(&s_mqtt_buf[i], vh, 10U);                        // 写入可变头
	i = (uint16_t)(i + 10U);                                // 前移
	s_mqtt_buf[i++] = (uint8_t)(cid_len >> 8);              // 客户端 ID 长度高字节
	s_mqtt_buf[i++] = (uint8_t)(cid_len & 0xFFU);           // 客户端 ID 长度低字节
	memcpy(&s_mqtt_buf[i], cid, cid_len);                   // 写入客户端 ID 字符串
	i = (uint16_t)(i + cid_len);                            // 得出总报文长度

	return mqtt_send_raw(s_mqtt_buf, i);                    // 经 TCP 发出登录包
}

static uint8_t mqtt_subscribe(const char *topic)            // 构造并发送 MQTT SUBSCRIBE 订阅报文（QoS0）
{
	uint16_t tlen = (uint16_t)strlen(topic);                // 主题字符串长度
	uint16_t i = 0U;                                        // 报文写指针
	uint32_t remain = (uint32_t)(2U + 2U + tlen + 1U);      // 报文号 + 主题长 + 主题 + QoS
	uint8_t vl;                                             // 剩余长度编码字节数

	s_mqtt_buf[i++] = 0x82U;                                // 固定头：SUBSCRIBE（QoS1 规定固定标志位）
	vl = mqtt_varint(&s_mqtt_buf[i], remain);               // 写入剩余长度
	i = (uint16_t)(i + vl);                                 // 前移
	s_mqtt_buf[i++] = 0x00U;                                // Packet ID 高字节
	s_mqtt_buf[i++] = 0x01U;                                // Packet ID 低字节（固定 1）
	s_mqtt_buf[i++] = (uint8_t)(tlen >> 8);                 // 主题长度高字节
	s_mqtt_buf[i++] = (uint8_t)(tlen & 0xFFU);              // 主题长度低字节
	memcpy(&s_mqtt_buf[i], topic, tlen);                    // 写入主题串
	i = (uint16_t)(i + tlen);                               // 前移
	s_mqtt_buf[i++] = 0x00U;                                // 请求服务质量 QoS0

	return mqtt_send_raw(s_mqtt_buf, i);                    // 发送订阅请求
}

static uint8_t mqtt_publish(const char *topic, const char *payload)  // 构造并发送 MQTT PUBLISH QoS0 上报报文
{
	uint16_t tlen = (uint16_t)strlen(topic);                // 主题名长度
	uint16_t plen = (uint16_t)strlen(payload);              // 消息内容长度
	uint16_t i = 0U;                                        // 报文写指针
	uint32_t remain = (uint32_t)(2U + tlen + plen);         // 剩余长度
	uint8_t vl;                                             // 变长编码字节数

	if (g_esp_state != ESP_ST_MQTT)                         // 还没连上 MQTT 不发空包
	{
		return 0U;                                          // 直接返回未发送
	}

	if ((uint32_t)(5U + remain) > sizeof(s_mqtt_buf))       // 防超长消息越界
	{
		return 0U;                                          // 过长保护退出
	}

	s_mqtt_buf[i++] = 0x30U;                                // 固定头：PUBLISH QoS0
	vl = mqtt_varint(&s_mqtt_buf[i], remain);               // 写入剩余长度
	i = (uint16_t)(i + vl);                                 // 前移
	s_mqtt_buf[i++] = (uint8_t)(tlen >> 8);                 // 主题长度高字节
	s_mqtt_buf[i++] = (uint8_t)(tlen & 0xFFU);              // 主题长度低字节
	memcpy(&s_mqtt_buf[i], topic, tlen);                    // 拷贝主题
	i = (uint16_t)(i + tlen);                               // 前移
	memcpy(&s_mqtt_buf[i], payload, plen);                  // 拷贝消息体
	i = (uint16_t)(i + plen);                               // 累加总长度

	return mqtt_send_raw(s_mqtt_buf, i);                    // 经 TCP 发出上报消息
}

static uint8_t mqtt_ping(void)                              // 发 2 字节 MQTT PINGREQ 心跳包
{
	static const uint8_t ping[2] = {0xC0U, 0x00U};          // 固定 2 字节心跳报文

	return mqtt_send_raw(ping, 2U);                         // 发出保活心跳
}

static uint8_t net_connect(void)                            // 连手机 Wi-Fi 热点、建 TCP 并完成 MQTT 登录与订阅
{
	char cmd[192];                                          // AT 指令拼装缓冲
	char msg[96];                                           // 日志拼接缓冲
	uint8_t i;                                              // 候选 Broker 下标

	// 1. 直接按已经生效的 Station 模式连接 2.4GHz 热点
	snprintf(cmd, sizeof(cmd), "AT+CWJAP=\"%s\",\"%s\"\r\n", WIFI_SSID, WIFI_PASS);
	snprintf(msg, sizeof(msg), "[ESP] join %s ...\r\n", WIFI_SSID);
	ota_uart_send_str(msg);                                 // 提示正在连接哪个热点

	if (esp_at(cmd, 20000U) == 0U)                          // 最多等 20 秒拿 IP
	{
		ota_uart_send_str("[ESP] wifi fail, check hotspot on / 2.4G / password\r\n");
		g_esp_state = ESP_ST_AT;                            // 停留在 AT 就绪态
		return 0U;                                          // 等待外层重试
	}

	g_esp_state = ESP_ST_WIFI;                              // Wi-Fi 拿到 IP
	ota_uart_send_str("[ESP] wifi ok\r\n");                 // 打印热点连接成功

	// 2. 轮流尝试候选公共 MQTT Broker：建 TCP -> CONNECT -> SUBSCRIBE
	for (i = 0U; i < (uint8_t)BROKER_NUM; i++)
	{
		snprintf(cmd, sizeof(cmd), "AT+CIPSTART=\"TCP\",\"%s\",%u\r\n",
			s_brokers[i], (unsigned int)MQTT_PORT);
		if (esp_at(cmd, 8000U) == 0U)                       // TCP 握手失败则关掉换下一家
		{
			snprintf(msg, sizeof(msg), "[ESP] %s tcp fail\r\n", s_brokers[i]);
			ota_uart_send_str(msg);                         // 打印失败的服务器名
			esp_at("AT+CIPCLOSE\r\n", 1000U);               // 清理半开连接
			continue;                                       // 试下一个 Broker
		}

		if ((mqtt_connect(MQTT_CLIENT_ID) != 0U) && (mqtt_subscribe(TOPIC_CMD) != 0U))
		{
			s_broker_idx = i;                               // 记下当前连上的服务器序号
			g_esp_state = ESP_ST_MQTT;                      // 状态升为 MQTT 已连接
			snprintf(msg, sizeof(msg), "[ESP] mqtt ready @ %s\r\n", s_brokers[i]);
			ota_uart_send_str(msg);                         // 打印连接成功
			esp_publish_state("online");                    // 上线第一时间报一条 online 到 lock/state
			return 1U;                                      // 连网闭环全部跑通
		}

		snprintf(msg, sizeof(msg), "[ESP] %s rejected, try next\r\n", s_brokers[i]);
		ota_uart_send_str(msg);                             // 打印被拒提示
		esp_at("AT+CIPCLOSE\r\n", 1000U);                   // 关闭连接
		vTaskDelay(pdMS_TO_TICKS(500U));                    // 稍停半秒换下一个
	}

	ota_uart_send_str("[ESP] all brokers failed\r\n");      // 全部公共服务器都不可达
	g_esp_state = ESP_ST_WIFI;                              // 保留在 Wi-Fi 已连态
	return 0U;                                              // 返回失败等重连
}

static void esp_hw_enable(void)                             // 拉高 PC7 使能 ESP-01S 并挂上 USART3 中断接收
{
	esp_flush();                                            // 清空接收环形缓冲
	s_ipd_len = 0U;                                         // 清空 IPD 拼帧缓存
	HAL_GPIO_WritePin(WIFI_EN_GPIO_Port, WIFI_EN_Pin, GPIO_PIN_SET);  // PC7 置高使能模组
	HAL_NVIC_SetPriority(USART3_IRQn, 6U, 0U);              // 抢占优先级 6（>= FreeRTOS MAX_SYSCALL 阈值 5）
	HAL_NVIC_EnableIRQ(USART3_IRQn);                        // 打开 USART3 全局中断
	HAL_UART_Receive_IT(&huart3, &s_rx_byte, 1U);           // 挂上第一字节中断接收
}

static const char *esp_state_name(uint8_t st)               // 把网络状态枚举转成简洁文字
{
	switch (st)
	{
		case ESP_ST_AT:   return "at";                      // AT 就绪
		case ESP_ST_WIFI: return "wifi";                    // Wi-Fi 已连
		case ESP_ST_MQTT: return "mqtt";                    // MQTT 在线
		default:          return "off";                     // 离线
	}
}

static void vEspTask(void *pvParameters)                    // ESP-01S 联网、MQTT 收发、保活与断线重连后台任务
{
	uint8_t tries;                                          // 上电 AT 握手尝试次数
	uint8_t cmd_r;                                          // MQTT 下行解析出的控制动作
	char buf[256];                                          // 串口下行捞包缓冲
	char msg[128];                                          // 串口日志拼装缓冲
	char pub_copy[48];                                      // 待上报消息局部副本
	uint16_t n;                                             // 本轮捞到的下行字节数
	uint32_t last_ping = 0U;                                // 上一次发心跳保活的时间戳

	(void)pvParameters;                                     // 消除未用参数警告

	esp_hw_enable();                                        // 打开 PC7 并启动 USART3 中断接收
	vTaskDelay(pdMS_TO_TICKS(1000U));                       // 等 ESP-01S 上电稳态吐完开机信息
	ota_uart_send_str("[ESP] start, USART3 115200\r\n");    // 报告联网任务已启动

	for (;;)                                                // 最外层恢复循环：掉线或模块重供电都能自动拉起
	{
		// 1. 先做 AT 握手，失败每 5 秒重试一次（不永久死等，方便后开模块电源）
		g_esp_state = ESP_ST_OFF;                           // 重置为离线态
		for (tries = 0U; tries < 3U; tries++)               // 连试 3 次 AT
		{
			if (esp_at("AT\r\n", 1500U) != 0U)              // 模块应答 OK
			{
				g_esp_state = ESP_ST_AT;                    // 升为 AT 就绪态
				break;                                      // 跳出握手重试
			}
			vTaskDelay(pdMS_TO_TICKS(300U));                // 间隔 300ms 再发
		}

		if (g_esp_state != ESP_ST_AT)                       // 连续 3 次没回 AT
		{
			ota_uart_send_str("[ESP] AT no reply, retry in 5s\r\n");  // 打印无应答提示
			if (s_req_status != 0U)                         // 如果用户刚敲了 E 查状态顺带答复一次
			{
				s_req_status = 0U;                          // 清请求标志
				ota_uart_send_str("[ESP] state=off broker=none\r\n");
			}
			vTaskDelay(pdMS_TO_TICKS(5000U));               // 等 5 秒再重试 AT
			continue;                                       // 重新握手
		}

		ota_uart_send_str("[ESP] at ok\r\n");               // 打印 AT 握手通过
		esp_at("ATE0\r\n", 1000U);                          // 关闭回显，减少串口缓冲负担
		esp_at("AT+GMR\r\n", 2000U);                        // 顺带查一次模组固件版本

		// 切到 Station 模式后必须软件重启一次，00170901 老固件才能生效
		esp_at("AT+CWMODE=1\r\n", 1500U);                   // 写入无线客户端模式配置
		esp_flush();                                        // 清空准备重启
		ota_uart_send_str("[ESP] >> AT+RST\r\n");           // 打印重启指令提示
		esp_send("AT+RST\r\n");                             // 重启模组让 CWMODE=1 真正生效
		vTaskDelay(pdMS_TO_TICKS(2500U));                   // 等待模组重启并吐完启动信息
		esp_flush();                                        // 清掉上电乱码和启动横幅
		esp_at("AT\r\n", 1500U);                            // 确认重启后指令通道恢复
		esp_at("ATE0\r\n", 1000U);                          // 重启后重新关闭回显

		// 2. 连 Wi-Fi 并连上公共 MQTT Broker，失败每 10 秒重试
		while (net_connect() == 0U)
		{
			if (s_req_status != 0U)                         // 重连途中若收到串口 E 查询，回一句实时态
			{
				s_req_status = 0U;                          // 清请求标志
				snprintf(msg, sizeof(msg), "[ESP] state=%s broker=none sub=%s pub=%s\r\n",
					esp_state_name(g_esp_state), TOPIC_CMD, TOPIC_STATE);
				ota_uart_send_str(msg);                     // 输出状态
			}
			ota_uart_send_str("[ESP] retry in 10s\r\n");    // 打印等待重试提示
			vTaskDelay(pdMS_TO_TICKS(10000U));              // 等 10 秒再试连网
		}

		last_ping = HAL_GetTick();                          // 记下刚连上时的心跳基准时刻

		// 3. MQTT 在线主循环：处理 E 查询、待上报消息、下行指令与 30s 保活
		for (;;)
		{
			// (1) 处理串口 E 命令：打印当前联网态、Broker 和收发主题
			if (s_req_status != 0U)
			{
				s_req_status = 0U;                          // 清掉查询请求
				snprintf(msg, sizeof(msg), "[ESP] state=%s broker=%s sub=%s pub=%s\r\n",
					esp_state_name(g_esp_state),
					(g_esp_state == ESP_ST_MQTT) ? s_brokers[s_broker_idx] : "none",
					TOPIC_CMD,
					TOPIC_STATE);
				ota_uart_send_str(msg);                     // 发往调试串口
			}

			// (2) 处理异步待上报的状态消息，串行发出防止抢串口
			if ((s_pub_pending != 0U) && (g_esp_state == ESP_ST_MQTT))
			{
				s_pub_pending = 0U;                         // 先清标志
				memcpy(pub_copy, s_pub_msg, sizeof(pub_copy));  // 拷贝局部副本再发
				pub_copy[sizeof(pub_copy) - 1U] = '\0';     // 确保结尾安全
				mqtt_publish(TOPIC_STATE, pub_copy);        // 发布到 lock/state
			}

			// (3) 收取 MQTT 下行数据并拆包执行远程开锁/关锁
			n = esp_drain(buf, sizeof(buf), 200U);          // 200ms 窗口检查下行字节
			if (n > 0U)                                     // 确实收到模组数据
			{
				cmd_r = mqtt_feed(buf, n);                  // 切分 +IPD 帧并解析 MQTT 报文
				if (cmd_r == 1U)                            // 收到 "open"
				{
					ota_uart_send_str("[ESP] remote open\r\n");  // 打印远程开锁日志
					lock_request(SRC_NET);                  // 走统一互斥开锁入口打开 PE0 三秒
					esp_publish_state("open");              // 回报一条 open 状态到 lock/state
				}
				else if (cmd_r == 2U)                       // 收到 "close"
				{
					ota_uart_send_str("[ESP] remote close\r\n");  // 打印远程关锁日志
					lock_close();                           // 立即拉低 PE0 落锁
					esp_publish_state("close");             // 回报一条 close 状态到 lock/state
				}

				if (strstr(buf, "CLOSED") != NULL)          // 检测到服务器主动断开了 TCP
				{
					ota_uart_send_str("[ESP] tcp closed, reconnect\r\n");
					g_esp_state = ESP_ST_AT;                // 退回 AT 态准备重连
					break;                                  // 跳出在线主循环重连
				}
			}

			// (4) 每 30 秒发一次 MQTT PINGREQ 保活
			if ((HAL_GetTick() - last_ping) >= MQTT_PING_MS)
			{
				last_ping = HAL_GetTick();                  // 刷新心跳时刻
				if (mqtt_ping() == 0U)                      // 心跳发不出说明连接已断
				{
					ota_uart_send_str("[ESP] ping fail, reconnect\r\n");
					g_esp_state = ESP_ST_AT;                // 状态回退
					esp_at("AT+CIPCLOSE\r\n", 1500U);       // 尝试关一次残余连接
					break;                                  // 跳出内层回外层整套重连
				}
			}

			vTaskDelay(pdMS_TO_TICKS(100U));                // 每轮让出 100ms CPU
		}
	}
}

void esp_start(void)                                        // 清零状态并创建 ESP-01S + MQTT 后台任务
{
	g_esp_state = ESP_ST_OFF;                               // 初始状态置离线
	s_req_status = 0U;                                      // 清查询标志
	s_pub_pending = 0U;                                     // 清待发布标志
	s_pub_msg[0] = '\0';                                    // 清待发布载荷

	xTaskCreate(vEspTask, "ESP", 512U, NULL, 2U, NULL);     // 创建优先级 2 的联网任务（512 字 / 2KB 栈）
}

void esp_publish_state(const char *evt)                     // 供外部模块异步上报门锁状态到 lock/state
{
	if (evt == NULL)                                        // 空指针保护
	{
		return;                                             // 直接返回
	}

	snprintf(s_pub_msg, sizeof(s_pub_msg), "%s", evt);      // 拷进静态待发布缓冲
	s_pub_pending = 1U;                                     // 置位请求由 vEspTask 串行发出
}

void esp_req_status(void)                                   // 供串口 E 命令触发查询联网与 Broker 状态
{
	s_req_status = 1U;                                      // 置位标记由 vEspTask 统一打印
}
