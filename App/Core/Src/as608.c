#include "as608.h"                                          // AS608 驱动接口与确认码定义
#include "usart.h"                                          // CubeMX 已初始化好的 huart4 句柄（57600）
#include "ota_service.h"                                    // ota_uart_send_str 串口日志输出
#include "FreeRTOS.h"                                       // FreeRTOS 内核定义
#include "task.h"                                           // vTaskDelay / xTaskGetSchedulerState
#include <stdio.h>                                          // snprintf 拼装调试信息

static void as608_delay(uint32_t ms)                        // 调度器启动后让出 CPU，启动前走 HAL 延时
{
	if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)  // 判断 FreeRTOS 是否已在运行
	{
		vTaskDelay(pdMS_TO_TICKS(ms));                      // 阻塞出让 CPU 给其他任务
	}
	else
	{
		HAL_Delay(ms);                                      // 调度前退回普通毫秒延时
	}
}

static void as608_flush(void)                               // 发命令前清空 UART4 残留接收字节与溢出标志
{
	volatile uint32_t dummy;                                // 读取寄存器用的哑元变量
	uint16_t guard = 256U;                                  // 死循环保护上限

	__HAL_UART_CLEAR_OREFLAG(&huart4);                      // 清除可能挂住接收的溢出错误标志
	while (guard > 0U)                                      // 最多排空 256 字节
	{
		guard--;                                            // 保护计数递减
		if ((huart4.Instance->SR & USART_SR_RXNE) != 0U)    // 接收寄存器里还有残余字节
		{
			dummy = huart4.Instance->DR;                    // 读走 DR 自动清零 RXNE
			(void)dummy;                                    // 消除未用变量警告
		}
		else
		{
			break;                                          // 接收寄存器已干净，退出排空
		}
	}
}

static uint8_t as608_send(uint8_t cmd, const uint8_t *params, uint16_t plen)  // 组帧并发送一条 AS608 命令包
{
	uint8_t buf[64];                                        // 单包发送缓冲
	uint16_t i = 0U;                                        // 发送缓冲当前写入长度
	uint16_t len;                                           // 包长度字段（指令 1 + 参数 plen + 校验 2）
	uint16_t sum = 0U;                                      // 校验和累加器
	uint16_t k;                                             // 循环下标（块首声明兼容 C89）

	if (plen > 50U)                                         // 参数超长保护，防止数组越界
	{
		return 1U;                                          // 返回打包失败
	}

	len = (uint16_t)(1U + plen + 2U);                       // 计算协议规定的包长度
	buf[i++] = 0xEFU;                                       // 包头高字节
	buf[i++] = 0x01U;                                       // 包头低字节
	buf[i++] = 0xFFU;                                       // 默认模块地址字节 1
	buf[i++] = 0xFFU;                                       // 默认模块地址字节 2
	buf[i++] = 0xFFU;                                       // 默认模块地址字节 3
	buf[i++] = 0xFFU;                                       // 默认模块地址字节 4
	buf[i++] = 0x01U;                                       // 包标识：0x01 代表命令包
	buf[i++] = (uint8_t)(len >> 8);                         // 长度高字节
	buf[i++] = (uint8_t)(len & 0xFFU);                      // 长度低字节
	buf[i++] = cmd;                                         // 本次指令码

	for (k = 0U; k < plen; k++)                             // 依次填入指令参数
	{
		buf[i++] = params[k];                               // 拷贝参数字节
	}

	for (k = 6U; k < i; k++)                                // 从包标识起累加到最后一个参数
	{
		sum = (uint16_t)(sum + buf[k]);                     // 累加计算校验和
	}

	buf[i++] = (uint8_t)(sum >> 8);                         // 校验和高字节
	buf[i++] = (uint8_t)(sum & 0xFFU);                      // 校验和低字节

	as608_flush();                                          // 发新包前先清掉残留杂字节
	return (HAL_UART_Transmit(&huart4, buf, i, 200U) == HAL_OK) ? 0U : 1U;  // 通过 UART4 发给指纹头
}

static uint8_t as608_getc(uint8_t *b, uint32_t timeout_ms)  // 紧凑轮询接收 1 字节，防止 57600 波特率漏字节
{
	uint32_t start = HAL_GetTick();                         // 记录开始等待时刻

	while ((HAL_GetTick() - start) < timeout_ms)            // 在超时窗口内紧凑查状态寄存器
	{
		if ((huart4.Instance->SR & USART_SR_RXNE) != 0U)    // 硬件收到了新字节
		{
			*b = (uint8_t)(huart4.Instance->DR & 0xFFU);    // 取出接收到的字节
			return 0U;                                      // 返回接收成功
		}
	}

	return 1U;                                              // 超时没收到字节
}

static uint8_t as608_recv(uint8_t *ack, uint16_t *alen, uint32_t timeout_ms)  // 接收一个完整 AS608 应答包
{
	uint8_t b = 0U;                                         // 临时单字节缓存
	uint8_t h = 0U;                                         // 包头第二字节缓存
	uint8_t idx = 0U;                                       // 载荷写入下标
	uint8_t k;                                              // 地址跳过计数变量
	uint16_t len = 0U;                                      // 应答包有效长度
	uint32_t start = HAL_GetTick();                         // 记录找包头起始时刻

	// 1. 在超时时间内定位包头 0xEF 0x01
	for (;;)
	{
		if ((HAL_GetTick() - start) >= timeout_ms)          // 等包头总时间耗尽
		{
			return 1U;                                      // 返回接收超时
		}

		if (as608_getc(&b, 20U) != 0U)                      // 每次最多等 20ms 取首字节
		{
			continue;                                       // 没等到继续查总超时
		}

		if (b != 0xEFU)                                     // 不是包头第一字节
		{
			continue;                                       // 丢掉杂字节继续找
		}

		if ((as608_getc(&h, 20U) == 0U) && (h == 0x01U))    // 紧接着收到 0x01 说明包头对齐了
		{
			break;                                          // 跳出开始收后续字段
		}
	}

	// 2. 跳过 4 字节芯片地址 + 1 字节包标识
	for (k = 0U; k < 5U; k++)
	{
		if (as608_getc(&b, 100U) != 0U)                     // 任意一字节超时就判失败
		{
			return 1U;                                      // 返回残包错误
		}
	}

	// 3. 接收 2 字节包长度（包含确认码、返回参数和 2 字节校验）
	if (as608_getc(&b, 100U) != 0U)                         // 读长度高字节
	{
		return 1U;                                          // 失败退出
	}
	len = (uint16_t)((uint16_t)b << 8);                     // 存入高 8 位

	if (as608_getc(&b, 100U) != 0U)                         // 读长度低字节
	{
		return 1U;                                          // 失败退出
	}
	len = (uint16_t)(len | b);                              // 合成完整包长度

	if ((len == 0U) || (len > 32U))                         // 长度非法防缓冲区越界
	{
		return 1U;                                          // 返回异常包长
	}

	// 4. 接收包体全部字节（ack[0] 就是确认码）
	for (idx = 0U; idx < (uint8_t)len; idx++)
	{
		if (as608_getc(&ack[idx], 100U) != 0U)              // 按长度收齐确认码与参数
		{
			return 1U;                                      // 中途断包退出
		}
	}

	*alen = len;                                            // 回填实际收到的包长度
	return 0U;                                              // 整包接收成功
}

static uint8_t as608_cmd(uint8_t cmd, const uint8_t *params, uint16_t plen, uint32_t timeout_ms)  // 发指令并收应答确认码
{
	uint8_t ack[32];                                        // 应答包缓冲
	uint16_t alen = 0U;                                     // 应答包长度

	if (as608_send(cmd, params, plen) != 0U)                // 发命令帧
	{
		return AS608_ERR_COMM;                              // 发送失败
	}

	if (as608_recv(ack, &alen, timeout_ms) != 0U)           // 等应答帧
	{
		return AS608_ERR_COMM;                              // 超时或残包
	}

	return ack[0];                                          // 返回模块确认码
}

static uint8_t as608_genimg(uint8_t *code)                  // 控制指纹头采集一次图像，code 带回确认码
{
	uint8_t st = as608_cmd(0x01U, NULL, 0U, 1500U);         // 发 PS_GetImage 指令

	*code = st;                                             // 保存确认码
	return (st == AS608_ERR_COMM) ? 1U : 0U;                // 通信通了返回 0，通信失败返回 1
}

static uint8_t as608_wait_press(uint32_t timeout_ms)        // 阻塞等待用户按上手指并成功采图
{
	uint32_t start = HAL_GetTick();                         // 记录起始等待时刻
	uint8_t code = 0U;                                      // 每次采图返回的确认码
	uint8_t shown = 0U;                                     // 异常码去重标志，防日志刷屏
	char msg[48];                                           // 日志缓冲

	for (;;)
	{
		if ((HAL_GetTick() - start) >= timeout_ms)          // 等待超时仍未按稳手指
		{
			return AS608_ERR_COMM;                          // 返回等待超时
		}

		if (as608_genimg(&code) == 0U)                      // 采图指令通讯正常
		{
			if (code == AS608_OK)                           // 成功采到清晰指纹图像
			{
				return AS608_OK;                            // 立刻返回成功
			}

			if (code != AS608_NO_FINGER)                    // 除“无手指”外的异常码报一次
			{
				if (shown == 0U)                            // 只提示一次
				{
					snprintf(msg, sizeof(msg), "[FP] genimg err=0x%02X\r\n", (unsigned int)code);
					ota_uart_send_str(msg);                 // 打印采图错误码
					shown = 1U;                             // 置已打印标志
				}
			}
		}

		as608_delay(80U);                                   // 间隔 80ms 再测并把 CPU 让给其他任务
	}
}

static uint8_t as608_wait_release(uint32_t timeout_ms)      // 等待用户手指离开指纹传感器
{
	uint32_t start = HAL_GetTick();                         // 记录起始时刻
	uint8_t code = 0U;                                      // 采图确认码

	for (;;)
	{
		if ((HAL_GetTick() - start) >= timeout_ms)          // 等抬手超时
		{
			return AS608_ERR_COMM;                          // 返回超时
		}

		if ((as608_genimg(&code) == 0U) && (code == AS608_NO_FINGER))  // 查到已经没有手指按着
		{
			return AS608_OK;                                // 抬手完成
		}

		as608_delay(80U);                                   // 间隔 80ms 出让 CPU
	}
}

uint8_t as608_init(void)                                    // 用默认口令 0x00000000 连试 3 次握手测试 AS608
{
	uint8_t pwd[4] = {0x00U, 0x00U, 0x00U, 0x00U};          // 模块出厂默认 4 字节口令
	uint8_t round;                                          // 握手重试轮次
	uint8_t st;                                             // 握手确认码

	for (round = 0U; round < 3U; round++)                   // 最多试 3 轮，兼容刚上电时的就绪延迟
	{
		st = as608_cmd(0x13U, pwd, 4U, 1000U);              // 发 PS_VfyPwd 验证口令
		if (st == AS608_OK)                                 // 握手通过
		{
			return AS608_OK;                                // 返回成功
		}
		as608_delay(100U);                                  // 隔 100ms 再试下一轮
	}

	return AS608_ERR_COMM;                                  // 连试 3 次均失败，判模块离线
}

uint8_t as608_count(uint16_t *cnt)                          // 查询指纹库里已录入的模板总个数
{
	uint8_t ack[32];                                        // 应答缓冲
	uint16_t alen = 0U;                                     // 应答包长度

	if (as608_send(0x1DU, NULL, 0U) != 0U)                  // 发 PS_ValidTempleteNum 指令
	{
		return AS608_ERR_COMM;                              // 发送失败
	}

	if (as608_recv(ack, &alen, 1000U) != 0U)                // 收应答包
	{
		return AS608_ERR_COMM;                              // 接收超时
	}

	if (ack[0] != AS608_OK)                                 // 确认码非 0
	{
		return ack[0];                                      // 返回模块错误码
	}

	*cnt = (uint16_t)(((uint16_t)ack[1] << 8) | ack[2]);    // 高字节在前解析模板总数
	return AS608_OK;                                        // 查询成功
}

uint8_t as608_search(uint16_t *page, uint16_t *score)       // 采图、提特征并搜索 0~999 号指纹页
{
	uint8_t ack[32];                                        // 应答包缓冲
	uint16_t alen = 0U;                                     // 应答包长度
	uint8_t buf_id = 0x01U;                                 // 特征存进 CharBuffer1
	uint8_t search[5] = {0x01U, 0x00U, 0x00U, 0x03U, 0xE7U};  // 用 Buffer1 从第 0 页起搜索 999 个
	uint8_t st;                                             // 步骤返回确认码

	st = as608_cmd(0x01U, NULL, 0U, 1500U);                 // 第 1 步：拍照采集指纹图像
	if (st != AS608_OK)                                     // 没指纹或采图失败直接返回
	{
		return st;                                          // 带回确认码（含 AS608_NO_FINGER）
	}

	st = as608_cmd(0x02U, &buf_id, 1U, 1500U);              // 第 2 步：把图像转成特征存进 Buffer1
	if (st != AS608_OK)                                     // 图像太模糊提不出特征
	{
		return st;                                          // 返回失败码
	}

	if (as608_send(0x04U, search, 5U) != 0U)                // 第 3 步：发 PS_Search 全局比对
	{
		return AS608_ERR_COMM;                              // 发送失败
	}

	if (as608_recv(ack, &alen, 1500U) != 0U)                // 等待搜索结果回包
	{
		return AS608_ERR_COMM;                              // 超时失败
	}

	if (ack[0] != AS608_OK)                                 // 未搜到（0x09）或其他错误
	{
		return ack[0];                                      // 原样返回确认码
	}

	*page = (uint16_t)(((uint16_t)ack[1] << 8) | ack[2]);   // 解析命中的指纹模板页号
	*score = (uint16_t)(((uint16_t)ack[3] << 8) | ack[4]);  // 解析本次匹配得分
	return AS608_OK;                                        // 返回匹配成功
}

uint8_t as608_enroll(uint16_t page)                         // 引导按两次同一手指并保存指纹模板到 page
{
	uint8_t buf1 = 0x01U;                                   // 第一次特征进 Buffer1
	uint8_t buf2 = 0x02U;                                   // 第二次特征进 Buffer2
	uint8_t store[3];                                       // 存模板参数：缓冲区号 + 2 字节页号
	uint8_t st;                                             // 每步指令确认码
	char msg[64];                                           // 串口引导提示缓冲

	store[0] = 0x01U;                                       // 把合成好的模板从 Buffer1 写进 Flash
	store[1] = (uint8_t)(page >> 8);                        // 页号高字节
	store[2] = (uint8_t)(page & 0xFFU);                     // 页号低字节

	ota_uart_send_str("[FP] put finger\r\n");               // 提示第一次放上手指
	st = as608_wait_press(20000U);                          // 最多等 20 秒
	if (st != AS608_OK)                                     // 超时未放手指
	{
		snprintf(msg, sizeof(msg), "[FP] press1 fail=0x%02X\r\n", (unsigned int)st);
		ota_uart_send_str(msg);                             // 打印失败原因
		return st;                                          // 退出录入
	}
	ota_uart_send_str("[FP] img1 ok\r\n");                  // 第一张图采集成功

	st = as608_cmd(0x02U, &buf1, 1U, 3000U);                // 第一次图像转特征存 Buffer1
	if (st != AS608_OK)                                     // 特征提取失败
	{
		snprintf(msg, sizeof(msg), "[FP] buf1 fail=0x%02X\r\n", (unsigned int)st);
		ota_uart_send_str(msg);                             // 打印报错
		return st;                                          // 退出录入
	}

	ota_uart_send_str("[FP] lift finger\r\n");              // 提示抬起手指再按第二次
	as608_wait_release(10000U);                             // 最多等 10 秒抬手

	ota_uart_send_str("[FP] put same finger again\r\n");    // 提示第二次按同一根手指
	st = as608_wait_press(20000U);                          // 最多等 20 秒
	if (st != AS608_OK)                                     // 超时没再按上去
	{
		snprintf(msg, sizeof(msg), "[FP] press2 fail=0x%02X\r\n", (unsigned int)st);
		ota_uart_send_str(msg);                             // 打印失败原因
		return st;                                          // 退出录入
	}
	ota_uart_send_str("[FP] img2 ok\r\n");                  // 第二张图采集成功

	st = as608_cmd(0x02U, &buf2, 1U, 3000U);                // 第二次图像转特征存 Buffer2
	if (st != AS608_OK)                                     // 特征提取失败
	{
		snprintf(msg, sizeof(msg), "[FP] buf2 fail=0x%02X\r\n", (unsigned int)st);
		ota_uart_send_str(msg);                             // 打印报错
		return st;                                          // 退出录入
	}

	st = as608_cmd(0x05U, NULL, 0U, 3000U);                 // 把 Buffer1 和 Buffer2 合并生成标准模板
	if (st != AS608_OK)                                     // 0x0A 说明两次不是同一根手指或按偏太大
	{
		snprintf(msg, sizeof(msg), "[FP] regmodel fail=0x%02X\r\n", (unsigned int)st);
		ota_uart_send_str(msg);                             // 打印合并失败
		return st;                                          // 退出录入
	}

	st = as608_cmd(0x06U, store, 3U, 3000U);                // 把合成模板永久写进模块内部页号
	snprintf(msg, sizeof(msg), "[FP] store page=%u st=0x%02X\r\n", (unsigned int)page, (unsigned int)st);
	ota_uart_send_str(msg);                                 // 打印存库结果
	return st;                                              // 返回最终确认码
}

uint8_t as608_delete(uint16_t page, uint16_t count)         // 从指定页号开始删除连续 count 个模板
{
	uint8_t d[4];                                           // 页号 2 字节 + 数量 2 字节

	d[0] = (uint8_t)(page >> 8);                            // 起始页高字节
	d[1] = (uint8_t)(page & 0xFFU);                         // 起始页低字节
	d[2] = (uint8_t)(count >> 8);                           // 删除个数高字节
	d[3] = (uint8_t)(count & 0xFFU);                        // 删除个数低字节
	return as608_cmd(0x0CU, d, 4U, 1000U);                  // 发 PS_DeletChar 指令
}

uint8_t as608_empty(void)                                   // 清空指纹模块里存的全部模板
{
	return as608_cmd(0x0DU, NULL, 0U, 2000U);               // 发 PS_Empty 指令
}
