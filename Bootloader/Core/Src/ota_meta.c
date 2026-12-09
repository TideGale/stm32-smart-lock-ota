#include "ota_meta.h"
#include "crc32.h"
#include "stm32f4xx_hal.h"

#define OTA_META_SECTOR    FLASH_SECTOR_2
#define META_CRC_LEN       (sizeof(ota_meta_t) - sizeof(uint32_t))

// 从固定 Flash 地址直接读取元数据结构体
void ota_meta_load(ota_meta_t *m)
{
	const ota_meta_t *p = (const ota_meta_t *)OTA_META_ADDR;

	*m = *p;
}

// 三重校验元数据有效性：魔数、CRC32、槽位范围
int ota_meta_is_valid(const ota_meta_t *m)
{
	uint32_t crc;

	if (m->magic != OTA_META_MAGIC)
	{
		return 0;
	}

	crc = crc32_calc((const uint8_t *)m, META_CRC_LEN);
	if (crc != m->crc_meta)
	{
		return 0;
	}

	if (m->active_slot > OTA_SLOT_B)
	{
		return 0;
	}

	return 1;
}

// 初始化出厂默认元数据：启动 A 槽、无试启动标记
void ota_meta_set_default(ota_meta_t *m)
{
	m->magic = OTA_META_MAGIC;
	m->active_slot = OTA_SLOT_A;
	m->trial = 0U;
	m->boot_count = 0U;
	m->crc_a = 0U;
	m->crc_b = 0U;
	m->ota_req = 0U;
	m->reserved[0] = 0U;
	m->reserved[1] = 0U;
	m->reserved[2] = 0U;
	m->crc_meta = crc32_calc((const uint8_t *)m, META_CRC_LEN);
}

// 擦除 F407 扇区 2 并按字写入元数据（返回 0 成功，-1 失败）
int ota_meta_save(const ota_meta_t *m)
{
	ota_meta_t tmp;
	FLASH_EraseInitTypeDef erase;
	uint32_t sector_err = 0U;
	const uint32_t *src;
	uint32_t i;

	tmp = *m;
	tmp.crc_meta = crc32_calc((const uint8_t *)&tmp, META_CRC_LEN);

	HAL_FLASH_Unlock();

	__HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
	                       FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);

	erase.TypeErase = FLASH_TYPEERASE_SECTORS;
	erase.Banks = FLASH_BANK_1;
	erase.Sector = OTA_META_SECTOR;
	erase.NbSectors = 1U;
	erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;

	if (HAL_FLASHEx_Erase(&erase, &sector_err) != HAL_OK)
	{
		HAL_FLASH_Lock();
		return -1;
	}

	src = (const uint32_t *)&tmp;
	for (i = 0U; i < (sizeof(ota_meta_t) / 4U); i++)
	{
		if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, OTA_META_ADDR + (i * 4U), src[i]) != HAL_OK)
		{
			HAL_FLASH_Lock();
			return -1;
		}
	}

	HAL_FLASH_Lock();
	return 0;
}

// 将槽位号转换为 Flash 起始地址
uint32_t ota_slot_addr(uint8_t slot)
{
	return (slot == OTA_SLOT_A) ? OTA_SLOT_A_ADDR : OTA_SLOT_B_ADDR;
}
