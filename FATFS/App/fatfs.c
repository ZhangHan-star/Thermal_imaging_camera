/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file   fatfs.c
  * @brief  Code for fatfs applications
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2025 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
#include "fatfs.h"

uint8_t retUSER;    /* Return value for USER */
char USERPath[4];   /* USER logical drive path */
FATFS USERFatFS;    /* File system object for USER logical drive */
FIL USERFile;       /* File object for USER */

/* USER CODE BEGIN Variables */
/* 注意：本文件没有 "USER CODE BEGIN Includes" 块（CubeMX 的 fatfs.c 模板里没有），
 * 所以 include 放在 Variables 块里 —— 这个块重新生成代码时一定会保留。
 * 否则 get_fattime() 里用到的 now 会报 "undeclared"。 */
#include "DS3231.h"

/* USER CODE END Variables */

void MX_FATFS_Init(void)
{
  /*## FatFS: Link the USER driver ###########################*/
  retUSER = FATFS_LinkDriver(&USER_Driver, USERPath);

  /* USER CODE BEGIN Init */
  /* additional user code for init */
  /* USER CODE END Init */
}

/**
  * @brief  Gets Time from RTC
  * @param  None
  * @retval Time in DWORD
  */
DWORD get_fattime(void)
{
  /* USER CODE BEGIN get_fattime */
  /* 用主循环每帧读到的 DS3231 时间（now 结构体），误差 <1 帧，
   * 不再在 FatFs 内部额外发起 I2C 事务。
   * FatFs 的时间格式（32 位打包）：
   *   bit31:25 年(自 1980) | bit24:21 月 | bit20:16 日
   *   bit15:11 时        | bit10:5  分 | bit4:0   秒/2 */
  uint32_t year = (uint32_t)now.year + 2000U;
  uint32_t mon  = (uint32_t)now.mon;
  uint32_t day  = (uint32_t)now.day;
  uint32_t hour = (uint32_t)now.hour;
  uint32_t min  = (uint32_t)now.min;
  uint32_t sec  = (uint32_t)now.sec;

  /* 时钟没接好 / 还没读到：now 里全是 0，写成 1980-01-01 00:00:00，
   * 不要往 FAT 里写非法日期（月 0、日 0 会让某些工具报错）。 */
  if ((mon < 1U) || (mon > 12U) || (day < 1U) || (day > 31U) ||
      (hour > 23U) || (min > 59U) || (sec > 59U) || (year < 1980U))
  {
    year = 1980U; mon = 1U; day = 1U; hour = 0U; min = 0U; sec = 0U;
  }

  return (((year - 1980U) & 0x7FU) << 25)
       | ((mon  & 0x0FU) << 21)
       | ((day  & 0x1FU) << 16)
       | ((hour & 0x1FU) << 11)
       | ((min  & 0x3FU) << 5)
       | ((sec / 2U) & 0x1FU);
  /* USER CODE END get_fattime */
}

/* USER CODE BEGIN Application */

/* USER CODE END Application */
