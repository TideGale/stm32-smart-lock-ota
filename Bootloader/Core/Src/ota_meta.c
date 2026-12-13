#include "ota_meta.h"                                       // 本模块结构体、分区地址与函数声明
#include "crc32.h"                                          // crc32_calc，算元数据自校验用
#include "stm32f4xx_hal.h"                                  // HAL_FLASH_* 系列 Flash 擦写接口

#define OTA_META_SECTOR     FLASH_SECTOR_2                  // F407 的 0x08008000 对应片内扇区 2（16KB）
#define META_CRC_LEN        (sizeof(ota_meta_t) - sizeof(uint32_t))  // 参与自校验的长度：24 - 4 = 20 字节

void ota_meta_load(ota_meta_t *m)                           // 从固定 Flash 地址把元数据读进内存
{
	const ota_meta_t *p = (const ota_meta_t *)OTA_META_ADDR;  // 把扇区 2 首地址强转成元数据指针

	*m = *p;                                                // 整体拷贝出来，读片内 Flash 不用解锁
}

int ota_meta_is_valid(const ota_meta_t *m)                  // 三道防线检查元数据可不可信（可信返回 1）
{
	uint32_t crc;                                           // 存放重新算出来的 CRC32

	if (m->magic != OTA_META_MAGIC)                         // 第一道：魔数不对说明从没初始化过或被擦成全 FF
	{
		return 0;                                           // 直接判定无效
	}

	crc = crc32_calc((const uint8_t *)m, META_CRC_LEN);     // 按前 20 字节重新算一遍 CRC32
	if (crc != m->crc_meta)                                 // 第二道：和存着的自校验对不上，说明写半截掉电或篡改了
	{
		return 0;                                           // 判定损坏
	}

	if (m->active_slot > OTA_SLOT_B)                        // 第三道：槽位号只能是 0（A）或 1（B）
	{
		return 0;                                           // 越界一样判无效
	}

	return 1;                                               // 三道都通过，这块元数据放心可用
}

void ota_meta_set_default(ota_meta_t *m)                    // 首次上电时填一套干净的出厂默认值
{
	m->magic = OTA_META_MAGIC;                              // 写上魔数，标识扇区 2 已初始化
	m->active_slot = OTA_SLOT_A;                            // 默认先跑 A 槽
	m->trial = 0U;                                          // 正常启动状态，不是刚升级试跑
	m->boot_count = 0U;                                     // 试启动重启计数清零
	m->crc_a = 0U;                                          // A 槽 CRC 暂未登记
	m->crc_b = 0U;                                          // B 槽 CRC 暂未登记
	m->ota_req = 0U;                                        // 没有挂起的升级请求
	m->reserved[0] = 0U;                                    // 保留字节全部清零，防止随机值把 CRC 搞乱
	m->reserved[1] = 0U;                                    // 同上
	m->reserved[2] = 0U;                                    // 同上
	m->crc_meta = crc32_calc((const uint8_t *)m, META_CRC_LEN);  // 所有字段填完最后再算自校验
}

int ota_meta_save(const ota_meta_t *m)                      // 把元数据刷回扇区 2（0 成功，-1 失败）
{
	ota_meta_t tmp;                                         // 本地备份一份，不动调用方传进来的结构体
	FLASH_EraseInitTypeDef erase;                           // HAL 扇区擦除参数包
	uint32_t sector_err = 0U;                               // 擦除万一出错时，HAL 会回填出错扇区号
	const uint32_t *src;                                    // 指向按 32 位字拆分后的待写数据
	uint32_t i;                                             // 按字写入的循环下标

	tmp = *m;                                               // 拷贝全部字段
	tmp.crc_meta = crc32_calc((const uint8_t *)&tmp, META_CRC_LEN);  // 按最终内容重算前 20 字节的 CRC

	HAL_FLASH_Unlock();                                     // 解锁 Flash 控制寄存器，不解锁写不进去

	__HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |  // 清掉之前可能残留的所有 Flash 标志位
	                       FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);

	erase.TypeErase = FLASH_TYPEERASE_SECTORS;              // F407 只能按扇区擦除
	erase.Banks = FLASH_BANK_1;                             // 512KB F407 都在 Bank1 上
	erase.Sector = OTA_META_SECTOR;                         // 只擦扇区 2
	erase.NbSectors = 1U;                                   // 只擦这 1 个扇区（16KB）
	erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;             // 2.7~3.6V 供电按 32 位并行度擦写（3.3V 系统必须选 RANGE_3）

	if (HAL_FLASHEx_Erase(&erase, &sector_err) != HAL_OK)   // 执行扇区擦除
	{
		HAL_FLASH_Lock();                                   // 哪怕失败也要把 Flash 锁回去防误操作
		return -1;                                          // 通知调用方擦除失败
	}

	src = (const uint32_t *)&tmp;                           // 把 24 字节结构体当成 6 个 32 位字来看待
	for (i = 0U; i < (sizeof(ota_meta_t) / 4U); i++)        // 逐个 32 位字写进扇区 2
	{
		if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, OTA_META_ADDR + (i * 4U), src[i]) != HAL_OK)  // 按字烧录到目标偏移地址
		{
			HAL_FLASH_Lock();                               // 写失败马上锁 Flash 退出
			return -1;                                      // 返回写入失败
		}
	}

	HAL_FLASH_Lock();                                       // 全部写完上锁保护 Flash
	return 0;                                               // 写入成功
}

uint32_t ota_slot_addr(uint8_t slot)                        // 把槽位编号翻译成片内 Flash 绝对地址
{
	return (slot == OTA_SLOT_A) ? OTA_SLOT_A_ADDR : OTA_SLOT_B_ADDR;  // 0 给 A 槽地址，其余给 B 槽地址
}
