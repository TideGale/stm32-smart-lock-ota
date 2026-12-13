#include "ota_service.h"                                    // 本模块对外声明和暂存地址宏
#include "main.h"                                           // HAL 与芯片宏定义
#include "usart.h"                                          // huart2 串口句柄
#include "w25q.h"                                           // W25Q128 外部 Flash 擦写读接口
#include "crc32.h"                                          // 流式与整块 CRC32 校验
#include "ota_meta.h"                                       // 扇区 2 元数据读写与分区地址
#include "periph_test.h"                                    // ESP-01S（USART3）回调转接函数
#include <stdio.h>                                          // snprintf 格式化日志
#include <string.h>                                         // strlen / memset / memcmp

#define OTA_CHUNK           256U                            // 每攒够 256 字节写一次 W25Q128（刚好一页）
#define OTA_W25Q_SECTOR     4096U                           // W25Q128 单个擦除扇区大小 4KB
#define OTA_RX_BUF_SIZE     2048U                           // 串口中断环形缓冲长度（够扛住页编程耗时不丢字节）
#define OTA_RECV_IDLE_MS    3000U                           // 收到数据后连续 3 秒没新字节就认为发完了

static uint8_t s_rx_buf[OTA_RX_BUF_SIZE];                   // 串口中断接收环形缓冲区
static volatile uint16_t s_rx_head = 0U;                    // 中断往这里写（写指针）
static volatile uint16_t s_rx_tail = 0U;                    // 主循环从这里取（读指针）
static volatile uint32_t s_rx_drop = 0U;                    // 缓冲区满导致丢弃的字节统计
static uint8_t s_rx_byte = 0U;                              // HAL 单字节中断接收暂存变量
static uint8_t s_blk_buf[OTA_CHUNK];                        // 256 字节搬运缓冲（写片外和校验回读共用）

void ota_uart_send_str(const char *str)                     // 通过 USART2 阻塞发一串调试字符
{
	HAL_UART_Transmit(&huart2, (uint8_t *)str, (uint16_t)strlen(str), 100U);  // 最长等 100ms 发完
}

void ota_uart_init(void)                                    // 初始化串口中断环形缓冲并挂起单字节接收
{
	s_rx_head = 0U;                                         // 写指针复位
	s_rx_tail = 0U;                                         // 读指针复位
	s_rx_drop = 0U;                                         // 丢包计数清零

	HAL_NVIC_SetPriority(USART2_IRQn, 5U, 0U);              // 设置 USART2 中断优先级
	HAL_NVIC_EnableIRQ(USART2_IRQn);                        // 使能 USART2 中断线
	HAL_UART_Receive_IT(&huart2, &s_rx_byte, 1U);           // 挂上第一次 1 字节中断接收
}

int ota_uart_getc(uint8_t *ch)                              // 从环形缓冲取 1 字节（取到返回 1，空返回 0）
{
	if (s_rx_tail == s_rx_head)                             // 头尾重合说明缓冲空
	{
		return 0;                                           // 没数据可取
	}

	*ch = s_rx_buf[s_rx_tail];                              // 取出当前尾位置字节
	s_rx_tail = (uint16_t)((s_rx_tail + 1U) % OTA_RX_BUF_SIZE);  // 尾指针前移一格，到末尾自动回绕
	return 1;                                               // 成功取到 1 字节
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)     // HAL 串口收满 1 字节后的总回调
{
	if (huart->Instance == USART2)                          // 判断是调试与升级串口 USART2
	{
		uint16_t next = (uint16_t)((s_rx_head + 1U) % OTA_RX_BUF_SIZE);  // 预计算下一个写指针位置

		if (next != s_rx_tail)                              // 只要没追上尾指针（留 1 格区分空满）就入队
		{
			s_rx_buf[s_rx_head] = s_rx_byte;                // 把刚收到的字节放进环形缓冲
			s_rx_head = next;                               // 更新写指针
		}
		else                                                // 缓冲彻底满仓了
		{
			s_rx_drop++;                                    // 记一笔丢包，方便发包结束后查对
		}

		HAL_UART_Receive_IT(&huart2, &s_rx_byte, 1U);       // 立刻重新挂下一字节接收，不断流
	}
	else if (huart->Instance == USART3)                     // 如果是 ESP-01S 所接的 USART3
	{
		periph_esp_rx_isr();                                // 转交外设测试模块把字节塞进 ESP 缓冲并续挂接收
	}
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)      // HAL 串口出错回调（过载/帧错/噪声后自动救活）
{
	if (huart->Instance == USART2)                          // 针对 USART2 清错误标志并续命接收
	{
		__HAL_UART_CLEAR_OREFLAG(huart);                    // 清溢出错误标志，不然串口中断会卡死
		__HAL_UART_CLEAR_FEFLAG(huart);                     // 清帧错误标志
		__HAL_UART_CLEAR_NEFLAG(huart);                     // 清噪声错误标志
		HAL_UART_Receive_IT(&huart2, &s_rx_byte, 1U);       // 重新挂单字节中断接收
	}
	else if (huart->Instance == USART3)                     // 针对 USART3 的报错同样要恢复接收
	{
		periph_esp_err_isr();                               // 清掉错误标志并重启 USART3 中断接收
	}
}

static uint8_t ota_running_slot(void)                       // 看当前程序自己跑在 A 槽还是 B 槽
{
	return (SCB->VTOR == OTA_SLOT_A_ADDR) ? OTA_SLOT_A : OTA_SLOT_B;  // 看中断向量表基址落在哪个槽
}

int ota_recv_package(void)                                  // 擦暂存区并通过串口流式收升级包（返回收到的字节数）
{
	char msg[128];                                          // 日志拼接缓冲
	uint32_t off;                                           // 写入偏移量（从 0 到 OTA_SLOT_SIZE）
	uint16_t n = 0U;                                        // 当前 256 字节小包攒了多少字节
	uint32_t total = 0U;                                    // 累计接收的总有效字节数
	uint32_t last;                                          // 上一次收到字节时的毫秒时刻（判空闲超时用）
	uint32_t crc = 0xFFFFFFFFU;                             // 边收边算的流式 CRC32 中间值
	uint32_t drop0;                                         // 开收前的历史丢包基线
	uint8_t ch = 0U;                                        // 从环形缓冲取出的单字节

	ota_uart_send_str("[OTA] erase stage area...\r\n");     // 提示上位机：正在擦除 208KB 暂存区，稍等片刻再发

	for (off = 0U; off < OTA_SLOT_SIZE; off += OTA_W25Q_SECTOR)  // 208KB 按 4KB 扇区一格一格擦（共 52 扇区）
	{
		if (w25q_sector_erase_4k(OTA_STAGE_ADDR + off) != 0U)  // 擦外部 W25Q128 当前 4K 扇区
		{
			ota_uart_send_str("[OTA] w25q erase timeout\r\n");  // 擦除超时报错退出
			return -1;                                      // 返回接收失败
		}
	}

	// 擦除过程中如果串口有干扰字节，趁开收前全倒掉
	while (ota_uart_getc(&ch) != 0)                         // 循环把缓冲抽干
	{
	}

	ota_uart_send_str("[OTA] ready, send .bin now (idle 3s ends)\r\n");  // 发出就绪暗号，上位机脚本等这行才开始灌包

	off = 0U;                                               // 写入偏移归零
	last = HAL_GetTick();                                   // 记录当前时刻
	drop0 = s_rx_drop;                                      // 记下当前丢包计数起点

	while (1)                                               // 主收包循环
	{
		if (ota_uart_getc(&ch) != 0)                        // 从中断缓冲取到 1 个新字节
		{
			s_blk_buf[n] = ch;                              // 塞进 256 字节页面缓冲
			n++;                                            // 页内偏移加 1
			total++;                                        // 总收包字节加 1
			crc = crc32_update(crc, &ch, 1U);               // 顺手增量算进流式 CRC32
			last = HAL_GetTick();                           // 刷新最近收到字节的时间戳

			if (n == OTA_CHUNK)                             // 攒满一整页 256 字节了
			{
				if (w25q_page_program(OTA_STAGE_ADDR + off, s_blk_buf, OTA_CHUNK) != 0U)  // 写入 W25Q128 当前页
				{
					ota_uart_send_str("[OTA] w25q program timeout\r\n");  // 写页超时，失败退出
					return -1;                              // 返回错误
				}
				off += OTA_CHUNK;                           // 暂存偏移推进 256 字节
				n = 0U;                                     // 页内计数清零，准备攒下一页

				if (off >= OTA_SLOT_SIZE)                   // 已经顶满整个 208KB 槽上限
				{
					break;                                  // 直接收工不再多收
				}
			}
		}
		else if ((total > 0U) && ((HAL_GetTick() - last) >= OTA_RECV_IDLE_MS))  // 已经开始收过字节，且连续 3 秒没新字节
		{
			break;                                          // 认为整包发完了，跳出收包循环
		}
	}

	// 最后一包不到 256 字节时，剩下空位填 0xFF 写完（和片内 Flash 空内容一致）
	if (n > 0U)                                             // 还有尾巴没刷进 Flash
	{
		memset(&s_blk_buf[n], 0xFF, OTA_CHUNK - n);         // 余下字节全填 0xFF
		if (w25q_page_program(OTA_STAGE_ADDR + off, s_blk_buf, OTA_CHUNK) != 0U)  // 把尾包刷进 W25Q128
		{
			ota_uart_send_str("[OTA] w25q tail program timeout\r\n");  // 尾包写入失败
			return -1;                                      // 返回错误
		}
	}

	snprintf(msg, sizeof(msg),                              // 汇报一共收了多少字节、CRC 和这次有没有丢包
		"[OTA] recv %lu bytes, crc=0x%08lX, dropped=%lu\r\n",
		(unsigned long)total,
		(unsigned long)(~crc),
		(unsigned long)(s_rx_drop - drop0));
	ota_uart_send_str(msg);                                 // 打印收包结果

	return (int)total;                                      // 返回收到的有效字节数
}

int ota_apply(void)                                         // 校验暂存包并刷进非活动槽，置试启动标记等重启（0 成功）
{
	char msg[128];                                          // 日志拼接缓冲
	ota_meta_t meta;                                        // 从扇区 2 读出来的元数据
	uint8_t running;                                        // 当前自己正在跑的槽号
	uint8_t target;                                         // 要写入的对端非活动槽号
	uint32_t addr;                                          // 对端目标槽的片内 Flash 起始地址
	uint8_t vec[8];                                         // 暂存区前 8 字节（主栈顶 SP 和复位入口 PC）
	uint32_t sp;                                            // 解析出来的主栈顶地址
	uint32_t pc;                                            // 解析出来的 Reset_Handler 入口地址
	uint8_t i;                                              // 判断前 8 字节是不是全 FF 的循环变量
	FLASH_EraseInitTypeDef erase;                           // HAL 片内扇区擦除参数包
	uint32_t sector_err = 0U;                               // 擦除异常时回填的扇区编号
	uint32_t off;                                           // 208KB 搬运与回读比对偏移量
	uint32_t crc;                                           // 刷完目标槽后重算的整槽 CRC32

	ota_meta_load(&meta);                                   // 先读出当前扇区 2 元数据
	if (ota_meta_is_valid(&meta) == 0)                      // 元数据不可信就不敢乱切槽
	{
		ota_uart_send_str("[OTA] meta invalid, refuse\r\n");  // 打印拒绝原因
		return -1;                                          // 返回失败
	}

	running = ota_running_slot();                           // 查自己现在跑在 A 还是 B
	target = (running == OTA_SLOT_A) ? OTA_SLOT_B : OTA_SLOT_A;  // 只允许刷对面那块非活动槽，绝不擦自己
	addr = ota_slot_addr(target);                           // 拿到目标槽片内地址

	// 第一步先检查暂存区包头前 8 字节向量表，空包或地址不对直接拦住，绝不瞎擦片内 Flash
	w25q_read_data(OTA_STAGE_ADDR, vec, 8U);                // 读暂存区头 8 字节
	sp = (uint32_t)vec[0]                                   // 按小端序拼出 32 位主栈顶 SP
	   | ((uint32_t)vec[1] << 8)
	   | ((uint32_t)vec[2] << 16)
	   | ((uint32_t)vec[3] << 24);
	pc = (uint32_t)vec[4]                                   // 按小端序拼出 32 位 Reset_Handler 地址 PC
	   | ((uint32_t)vec[5] << 8)
	   | ((uint32_t)vec[6] << 16)
	   | ((uint32_t)vec[7] << 24);

	snprintf(msg, sizeof(msg),                              // 把包头解析出的 SP/PC 和目标槽打印出来便于核对
		"[OTA] pkg sp=0x%08lX pc=0x%08lX -> slot=%s\r\n",
		(unsigned long)sp,
		(unsigned long)pc,
		(target == OTA_SLOT_A) ? "A" : "B");
	ota_uart_send_str(msg);                                 // 输出日志

	for (i = 0U; i < 8U; i++)                               // 扫一遍看看是不是根本没发过包的空白暂存区
	{
		if (vec[i] != 0xFFU)                                // 只要有一个字节不是 0xFF 就不是全空
		{
			break;                                          // 跳出检查
		}
	}
	if (i == 8U)                                            // 前 8 字节全 FF，说明暂存区是空的
	{
		ota_uart_send_str("[OTA] bad package: empty, refuse\r\n");  // 拒绝升级
		return -2;                                          // 返回空包错
	}

	if ((sp < 0x20000000U) || (sp > 0x20020000U))           // F407 的 128KB SRAM 范围是 0x20000000~0x20020000
	{
		ota_uart_send_str("[OTA] bad package: sp not in SRAM, refuse\r\n");  // 主栈顶不在 SRAM 里，肯定是错文件
		return -2;                                          // 拒绝刷写
	}

	if (((pc & 0x01U) == 0U) || (pc < addr) || (pc >= (addr + OTA_SLOT_SIZE)))  // Reset_Handler 必须带 Thumb 标志位且落在目标槽内
	{
		ota_uart_send_str("[OTA] bad package: reset vector not in target slot, refuse\r\n");  // 防止把 A 槽固件刷进 B 槽或坏地址
		return -3;                                          // 拒绝刷写
	}

	snprintf(msg, sizeof(msg),                              // 确认包头安全，开始提示搬运范围和方向
		"[OTA] apply: slot=%s -> slot=%s, %lu KB\r\n",
		(running == OTA_SLOT_A) ? "A" : "B",
		(target == OTA_SLOT_A) ? "A" : "B",
		(unsigned long)(OTA_SLOT_SIZE / 1024U));
	ota_uart_send_str(msg);                                 // 输出日志

	// 1. 按 F407 扇区划分擦除目标槽（A 槽占扇区 3~5，B 槽占扇区 6~7）
	HAL_FLASH_Unlock();                                     // 解锁片内 Flash
	__HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |  // 清除所有历史 Flash 状态标志
	                       FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);

	erase.TypeErase = FLASH_TYPEERASE_SECTORS;              // 按扇区擦除
	erase.Banks = FLASH_BANK_1;                             // 512KB F407 全部位于 Bank1
	erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;             // 3.3V 供电用 32 位并行度 RANGE_3
	if (target == OTA_SLOT_A)                               // 如果目标是 A 槽
	{
		erase.Sector = FLASH_SECTOR_3;                      // A 槽从扇区 3 起（16KB）
		erase.NbSectors = 3U;                               // 连续擦 3 个扇区（扇区 3:16K + 4:64K + 5:128K = 208KB）
	}
	else                                                    // 目标是 B 槽
	{
		erase.Sector = FLASH_SECTOR_6;                      // B 槽从扇区 6 起（128KB）
		erase.NbSectors = 2U;                               // 连续擦 2 个扇区（扇区 6:128K + 7:128K = 256KB）
	}

	if (HAL_FLASHEx_Erase(&erase, &sector_err) != HAL_OK)   // 执行片内目标槽擦除
	{
		HAL_FLASH_Lock();                                   // 失败锁回 Flash
		snprintf(msg, sizeof(msg), "[OTA] erase fail, sector=%lu\r\n", (unsigned long)sector_err);  // 打印出错扇区号
		ota_uart_send_str(msg);                             // 输出报错
		return -2;                                          // 返回擦除失败
	}

	// 2. 从外部 W25Q128 逐页读 256 字节，再按 32 位字写进片内目标槽（总计 208KB）
	for (off = 0U; off < OTA_SLOT_SIZE; off += OTA_CHUNK)   // 每次搬 256 字节
	{
		uint16_t j;                                         // 页内按 4 字节步进下标

		w25q_read_data(OTA_STAGE_ADDR + off, s_blk_buf, OTA_CHUNK);  // 从 W25Q128 读出当前 256 字节块
		for (j = 0U; j < OTA_CHUNK; j += 4U)                // 按 4 字节拼成一个 32 位字烧进片内 Flash
		{
			uint32_t w = (uint32_t)s_blk_buf[j]             // 小端序拼 32 位字（和 ARM 内存字节序一致）
			           | ((uint32_t)s_blk_buf[j + 1U] << 8)
			           | ((uint32_t)s_blk_buf[j + 2U] << 16)
			           | ((uint32_t)s_blk_buf[j + 3U] << 24);

			if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + off + j, w) != HAL_OK)  // 烧写单个 32 位字
			{
				HAL_FLASH_Lock();                           // 写失败马上锁回 Flash
				snprintf(msg, sizeof(msg), "[OTA] write fail at %lu\r\n", (unsigned long)(off + j));  // 打印出错偏移
				ota_uart_send_str(msg);                     // 输出报错
				return -3;                                  // 返回写入失败
			}
		}
	}

	HAL_FLASH_Lock();                                       // 全部搬完立刻给片内 Flash 上锁

	// 3. 整槽逐块回读比对，确认片内 Flash 和 W25Q128 里的每一个字节完全一致
	for (off = 0U; off < OTA_SLOT_SIZE; off += OTA_CHUNK)   // 依然按 256 字节分块比对
	{
		w25q_read_data(OTA_STAGE_ADDR + off, s_blk_buf, OTA_CHUNK);  // 重新从 W25Q128 读一块
		if (memcmp(s_blk_buf, (const void *)(addr + off), OTA_CHUNK) != 0)  // 发现这 256 字节里有对不上的
		{
			uint16_t k;                                     // 定位具体是哪一个字节错了

			for (k = 0U; k < OTA_CHUNK; k++)                // 逐字节找出第一个差异点
			{
				if (*(const uint8_t *)(addr + off + k) != s_blk_buf[k])  // 找到了不相等的位置
				{
					break;                                  // 停下方便后面打印对比值
				}
			}

			snprintf(msg, sizeof(msg),                      // 打印坏点偏移、片内值与外部值，方便定位 SPI 或 Flash 问题
				"[OTA] verify fail @%lu flash=0x%02X w25q=0x%02X\r\n",
				(unsigned long)(off + k),
				(unsigned int)(*(const uint8_t *)(addr + off + k)),
				(unsigned int)s_blk_buf[k]);
			ota_uart_send_str(msg);                         // 输出报错
			return -4;                                      // 返回校验失败（此时元数据还没改，重启仍跑旧槽）
		}
	}

	crc = crc32_flash(addr, OTA_SLOT_SIZE);                 // 回读全过关后，按片内实际数据重算整槽 208KB 的 CRC32
	snprintf(msg, sizeof(msg), "[OTA] verify ok, crc=0x%08lX\r\n", (unsigned long)crc);  // 打印算出来的最终校验值
	ota_uart_send_str(msg);                                 // 输出确认日志

	// 4. 更新扇区 2 元数据：记下新槽 CRC，切换 active_slot，打开 trial=1 等新固件自确认
	if (target == OTA_SLOT_A)                               // 更新对应槽的 CRC 字段
	{
		meta.crc_a = crc;                                   // 写回 A 槽新 CRC
	}
	else                                                    // 目标是 B 槽
	{
		meta.crc_b = crc;                                   // 写回 B 槽新 CRC
	}
	meta.active_slot = target;                              // 把下次启动目标切换到新槽
	meta.trial = 1U;                                        // 开启试启动标记（若新固件 3 次没确认就自动回滚）
	meta.boot_count = 0U;                                   // 试启动尝试次数清零
	meta.ota_req = 0U;                                      // 清除升级请求标记

	if (ota_meta_save(&meta) != 0)                          // 刷回扇区 2
	{
		ota_uart_send_str("[OTA] meta save fail\r\n");      // 写元数据失败报警
		return -5;                                          // 返回保存失败
	}

	snprintf(msg, sizeof(msg),                              // 汇报元数据已就绪
		"[OTA] meta saved: slot=%u trial=1 crc=0x%08lX\r\n",
		(unsigned int)meta.active_slot,
		(unsigned long)crc);
	ota_uart_send_str(msg);                                 // 输出状态
	ota_uart_send_str("[OTA] done, reboot to take effect\r\n");  // 提示可以重启切换了

	return 0;                                               // 全流程成功
}
