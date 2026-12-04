/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    sd_diskio.c
  * @brief   SD Disk I/O driver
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

/* Note: code generation based on sd_diskio_dma_template_bspv1.c v2.1.4
   as "Use dma template" is enabled. */

/* USER CODE BEGIN firstSection */
/* can be used to modify / undefine following code or add new definitions */
/* USER CODE END firstSection*/

/* Includes ------------------------------------------------------------------*/
#include "ff_gen_drv.h"
#include "sd_diskio.h"

#include <string.h>

/* Private typedef -----------------------------------------------------------*/
/* Private define ------------------------------------------------------------*/

 /*
 * the following Timeout is useful to give the control back to the applications
 * in case of errors in either BSP_SD_ReadCpltCallback() or BSP_SD_WriteCpltCallback()
 * the value by default is as defined in the BSP platform driver otherwise 30 secs
 */
/* 2 s (was 30 s): a card pulled during a transfer froze the UI for the whole timeout */
#define SD_TIMEOUT (2 * 1000)

#define SD_DEFAULT_BLOCK_SIZE 512

/*
 * Depending on the use case, the SD card initialization could be done at the
 * application level: if it is the case define the flag below to disable
 * the BSP_SD_Init() call in the SD_Initialize() and add a call to
 * BSP_SD_Init() elsewhere in the application.
 */
/* USER CODE BEGIN disableSDInit */
/* #define DISABLE_SD_INIT */
/* USER CODE END disableSDInit */

/*
 * when using cacheable memory region, it may be needed to maintain the cache
 * validity. Enable the define below to activate a cache maintenance at each
 * read and write operation.
 * Notice: This is applicable only for cortex M7 based platform.
 */
/* USER CODE BEGIN enableSDDmaCacheMaintenance */
/* D-cache is on (main.cpp MPU_Config, write-back): SD_read / SD_write below do the maintenance themselves */
#define ENABLE_SD_DMA_CACHE_MAINTENANCE  1
extern SD_HandleTypeDef hsd2;
/* USER CODE END enableSDDmaCacheMaintenance */

/*
* Some DMA requires 4-Byte aligned address buffer to correctly read/write data,
* in FatFs some accesses aren't thus we need a 4-byte aligned scratch buffer to correctly
* transfer data
*/
/* USER CODE BEGIN enableScratchBuffer */
/* SDMMC IDMA needs word-aligned buffers; FatFs passes buffer + offset for whole-sector transfers
   (file format 2, BMP rows): unaligned transfers go sector by sector through this buffer. */
#define ENABLE_SCRATCH_BUFFER
/* USER CODE END enableScratchBuffer */

/* Private variables ---------------------------------------------------------*/
#if defined(ENABLE_SCRATCH_BUFFER)
#if defined (ENABLE_SD_DMA_CACHE_MAINTENANCE)
ALIGN_32BYTES(static uint8_t scratch[BLOCKSIZE]); // 32-Byte aligned for cache maintenance
#else
__ALIGN_BEGIN static uint8_t scratch[BLOCKSIZE] __ALIGN_END;
#endif
#endif
/* Disk status */
static volatile DSTATUS Stat = STA_NOINIT;

static volatile  UINT  WriteStatus = 0, ReadStatus = 0;
/* Private function prototypes -----------------------------------------------*/
static DSTATUS SD_CheckStatus(BYTE lun);
DSTATUS SD_initialize (BYTE);
DSTATUS SD_status (BYTE);
DRESULT SD_read (BYTE, BYTE*, DWORD, UINT);
#if _USE_WRITE == 1
DRESULT SD_write (BYTE, const BYTE*, DWORD, UINT);
#endif /* _USE_WRITE == 1 */
#if _USE_IOCTL == 1
DRESULT SD_ioctl (BYTE, BYTE, void*);
#endif  /* _USE_IOCTL == 1 */

const Diskio_drvTypeDef  SD_Driver =
{
  SD_initialize,
  SD_status,
  SD_read,
#if  _USE_WRITE == 1
  SD_write,
#endif /* _USE_WRITE == 1 */

#if  _USE_IOCTL == 1
  SD_ioctl,
#endif /* _USE_IOCTL == 1 */
};

/* USER CODE BEGIN beforeFunctionSection */
/* can be used to modify / undefine following code or add new code */
/* USER CODE END beforeFunctionSection */

/* Private functions ---------------------------------------------------------*/

static int SD_CheckStatusWithTimeout(uint32_t timeout)
{
  uint32_t timer = HAL_GetTick();
  /* block until SDIO IP is ready again or a timeout occur */
  while(HAL_GetTick() - timer < timeout)
  {
    if (BSP_SD_GetCardState() == SD_TRANSFER_OK)
    {
      return 0;
    }
  }

  return -1;
}

static DSTATUS SD_CheckStatus(BYTE lun)
{
  Stat = STA_NOINIT;

  if(BSP_SD_GetCardState() == MSD_OK)
  {
    Stat &= ~STA_NOINIT;
  }

  return Stat;
}

/**
  * @brief  Initializes a Drive
  * @param  lun : not used
  * @retval DSTATUS: Operation status
  */
DSTATUS SD_initialize(BYTE lun)
{

#if !defined(DISABLE_SD_INIT)

  /* The card is initialised once (2026-11-27): Controller::sd_initialize already ran HAL_SD_Init, and initialising it
     again here (power cycle, CMD0 ...) right after troubled some cards. A card that answers in TRANSFER state is used as
     it is; one that does not (re-inserted, or left in an error state: the sample loader remounts after 3 failures) is
     initialised as before. */
  if ((hsd2.State != HAL_SD_STATE_RESET) && (BSP_SD_GetCardState() == SD_TRANSFER_OK))
  {
    Stat = SD_CheckStatus(lun);
  }
  else if(BSP_SD_Init() == MSD_OK)
  {
    Stat = SD_CheckStatus(lun);
  }

#else
  Stat = SD_CheckStatus(lun);
#endif

  return Stat;
}

/**
  * @brief  Gets Disk Status
  * @param  lun : not used
  * @retval DSTATUS: Operation status
  */
DSTATUS SD_status(BYTE lun)
{
  return SD_CheckStatus(lun);
}

/* USER CODE BEGIN beforeReadSection */
/* can be used to modify previous code / undefine following code / add new code */
/* USER CODE END beforeReadSection */
/**
  * @brief  Reads Sector(s)
  * @param  lun : not used
  * @param  *buff: Data buffer to store read data
  * @param  sector: Sector address (LBA)
  * @param  count: Number of sectors to read (1..128)
  * @retval DRESULT: Operation result
  */

/* Waits for the flag the SDMMC2 interrupt sets (1 done, 2 error, HAL_SD_ErrorCallback). On a timeout or an error the
   transfer is aborted: the IDMA must never write into a buffer that is gone (often a stack array), and the handle must
   be free for the next transfer (it stayed HAL_BUSY). */
static int SD_waitTransfer(volatile UINT *status_)
{
  const uint32_t t0 = HAL_GetTick();
  while ((*status_ == 0) && ((HAL_GetTick() - t0) < SD_TIMEOUT))
  {
  }
  if (*status_ == 1)
  {
    return 0;
  }
  HAL_SD_Abort(&hsd2);
  return -1;
}

static int SD_waitCardReady(void)
{
  const uint32_t t0 = HAL_GetTick();
  while ((HAL_GetTick() - t0) < SD_TIMEOUT)
  {
    if (BSP_SD_GetCardState() == SD_TRANSFER_OK)
    {
      return 0;
    }
  }
  return -1;
}

/* D-cache (write-back, main.cpp MPU_Config): a read target is cleaned + invalidated BEFORE the DMA (no dirty line of it
   may be evicted over the new data) and invalidated AFTER it (lines fetched speculatively meanwhile). Buffers not on a
   32-byte boundary go sector by sector through the aligned scratch, so maintenance never touches a neighbour. The
   status flag is cleared BEFORE the start: a short transfer can complete inside the call (the audio interrupt delays
   the return), and clearing it afterwards lost the completion (2 s stall, then an error). */
static DRESULT SD_readOnce(BYTE lun, BYTE *buff, DWORD sector, UINT count)
{
  DRESULT res = RES_ERROR;
  (void)lun;

  if (SD_CheckStatusWithTimeout(SD_TIMEOUT) < 0)
  {
    return res;
  }

  if (!((uint32_t)buff & 0x1F))
  {
    SCB_CleanInvalidateDCache_by_Addr((uint32_t*)buff, (int32_t)(count * BLOCKSIZE));
    ReadStatus = 0;
    if (BSP_SD_ReadBlocks_DMA((uint32_t*)buff, (uint32_t)sector, count) == MSD_OK)
    {
      if ((SD_waitTransfer(&ReadStatus) == 0) && (SD_waitCardReady() == 0))
      {
        SCB_InvalidateDCache_by_Addr((uint32_t*)buff, (int32_t)(count * BLOCKSIZE));
        res = RES_OK;
      }
    }
    else
    {
      HAL_SD_Abort(&hsd2);
    }
  }
  else
  {
    UINT i;
    for (i = 0; i < count; i++)
    {
      SCB_CleanInvalidateDCache_by_Addr((uint32_t*)scratch, BLOCKSIZE);
      ReadStatus = 0;
      if (BSP_SD_ReadBlocks_DMA((uint32_t*)scratch, (uint32_t)sector++, 1) != MSD_OK)
      {
        HAL_SD_Abort(&hsd2);
        break;
      }
      /* the card must be back in TRANSFER state before the next sector (as the write path; 2026-11-27) */
      if ((SD_waitTransfer(&ReadStatus) != 0) || (SD_waitCardReady() != 0))
      {
        break;
      }
      SCB_InvalidateDCache_by_Addr((uint32_t*)scratch, BLOCKSIZE);
      memcpy(buff, scratch, BLOCKSIZE);
      buff += BLOCKSIZE;
    }
    if (i == count)
    {
      res = RES_OK;
    }
  }
  return res;
}

/* USER CODE BEGIN beforeWriteSection */
/* can be used to modify previous code / undefine following code / add new code */
/* USER CODE END beforeWriteSection */
/**
  * @brief  Writes Sector(s)
  * @param  lun : not used
  * @param  *buff: Data to be written
  * @param  sector: Sector address (LBA)
  * @param  count: Number of sectors to write (1..128)
  * @retval DRESULT: Operation result
  */
#if _USE_WRITE == 1

/* D-cache: the source is cleaned before the DMA reads it (memory must hold what the CPU wrote). Status cleared before
   the start, abort on a timeout / error, and the card must leave programming before the next sector (see SD_read). */
static DRESULT SD_writeOnce(BYTE lun, const BYTE *buff, DWORD sector, UINT count)
{
  DRESULT res = RES_ERROR;
  (void)lun;

  if (SD_CheckStatusWithTimeout(SD_TIMEOUT) < 0)
  {
    return res;
  }

  if (!((uint32_t)buff & 0x1F))
  {
    SCB_CleanDCache_by_Addr((uint32_t*)buff, (int32_t)(count * BLOCKSIZE));
    WriteStatus = 0;
    if (BSP_SD_WriteBlocks_DMA((uint32_t*)buff, (uint32_t)sector, count) == MSD_OK)
    {
      if ((SD_waitTransfer(&WriteStatus) == 0) && (SD_waitCardReady() == 0))
      {
        res = RES_OK;
      }
    }
    else
    {
      HAL_SD_Abort(&hsd2);
    }
  }
  else
  {
    UINT i;
    for (i = 0; i < count; i++)
    {
      memcpy((void *)scratch, (const void *)buff, BLOCKSIZE);
      buff += BLOCKSIZE;
      SCB_CleanDCache_by_Addr((uint32_t*)scratch, BLOCKSIZE);
      WriteStatus = 0;
      if (BSP_SD_WriteBlocks_DMA((uint32_t*)scratch, (uint32_t)sector++, 1) != MSD_OK)
      {
        HAL_SD_Abort(&hsd2);
        break;
      }
      if ((SD_waitTransfer(&WriteStatus) != 0) || (SD_waitCardReady() != 0))
      {
        break;
      }
    }
    if (i == count)
    {
      res = RES_OK;
    }
  }
  return res;
}
#endif /* _USE_WRITE == 1 */

/* USER CODE BEGIN beforeIoctlSection */
/* can be used to modify previous code / undefine following code / add new code */
/* USER CODE END beforeIoctlSection */
/**
  * @brief  I/O control operation
  * @param  lun : not used
  * @param  cmd: Control code
  * @param  *buff: Buffer to send/receive control data
  * @retval DRESULT: Operation result
  */
/* Retries (2026-11-27): a transient CRC error or timeout no longer fails the FatFs call at once. A failed transfer is
   aborted, the card given back to TRANSFER state and the request tried again (SD_RETRIES times in all); a multi-sector
   request that still fails is then done sector by sector, each with its own retries. A card that does not return to
   TRANSFER state after the abort ends the retries at once (worst case ~4 s instead of many 2 s timeouts). No retry once the card is gone
   (detect pin), so pulling it out does not stall on timeouts. sdRetryCount / sdFailCount count them (debugger). */
#define SD_RETRIES 3
volatile uint32_t sdRetryCount = 0;
volatile uint32_t sdFailCount = 0;

/* abort, then wait for TRANSFER state; -1 when the card does not come back (no further retries: each would wait out
   the 2 s timeouts again) */
static int SD_recover(void)
{
  HAL_SD_Abort(&hsd2);
  if (SD_waitCardReady() != 0) return -1;
  HAL_Delay(2);
  return 0;
}

DRESULT SD_read(BYTE lun, BYTE *buff, DWORD sector, UINT count)
{
  for (uint8_t attempt = 0; attempt < SD_RETRIES; attempt++)
  {
    if (BSP_SD_IsDetected() != SD_PRESENT) return RES_NOTRDY;
    if (attempt) { sdRetryCount++; if (SD_recover() != 0) { sdFailCount++; return RES_ERROR; } }
    if (SD_readOnce(lun, buff, sector, count) == RES_OK) return RES_OK;
  }
  if (count > 1)
  {
    for (UINT i = 0; i < count; i++)
    {
      uint8_t attempt = 0;
      for (; attempt < SD_RETRIES; attempt++)
      {
        if (BSP_SD_IsDetected() != SD_PRESENT) return RES_NOTRDY;
        sdRetryCount++;
        if (SD_recover() != 0) { sdFailCount++; return RES_ERROR; }
        if (SD_readOnce(lun, buff + (i * BLOCKSIZE), sector + i, 1) == RES_OK) break;
      }
      if (attempt == SD_RETRIES) { sdFailCount++; return RES_ERROR; }
    }
    return RES_OK;
  }
  sdFailCount++;
  return RES_ERROR;
}

#if _USE_WRITE == 1
DRESULT SD_write(BYTE lun, const BYTE *buff, DWORD sector, UINT count)
{
  for (uint8_t attempt = 0; attempt < SD_RETRIES; attempt++)
  {
    if (BSP_SD_IsDetected() != SD_PRESENT) return RES_NOTRDY;
    if (attempt) { sdRetryCount++; if (SD_recover() != 0) { sdFailCount++; return RES_ERROR; } }
    if (SD_writeOnce(lun, buff, sector, count) == RES_OK) return RES_OK;
  }
  if (count > 1)
  {
    for (UINT i = 0; i < count; i++)
    {
      uint8_t attempt = 0;
      for (; attempt < SD_RETRIES; attempt++)
      {
        if (BSP_SD_IsDetected() != SD_PRESENT) return RES_NOTRDY;
        sdRetryCount++;
        if (SD_recover() != 0) { sdFailCount++; return RES_ERROR; }
        if (SD_writeOnce(lun, buff + (i * BLOCKSIZE), sector + i, 1) == RES_OK) break;
      }
      if (attempt == SD_RETRIES) { sdFailCount++; return RES_ERROR; }
    }
    return RES_OK;
  }
  sdFailCount++;
  return RES_ERROR;
}
#endif /* _USE_WRITE == 1 */

#if _USE_IOCTL == 1
DRESULT SD_ioctl(BYTE lun, BYTE cmd, void *buff)
{
  DRESULT res = RES_ERROR;
  BSP_SD_CardInfo CardInfo;

  if (Stat & STA_NOINIT) return RES_NOTRDY;

  switch (cmd)
  {
  /* Make sure that no pending write process */
  case CTRL_SYNC :
    res = RES_OK;
    break;

  /* Get number of sectors on the disk (DWORD) */
  case GET_SECTOR_COUNT :
    BSP_SD_GetCardInfo(&CardInfo);
    *(DWORD*)buff = CardInfo.LogBlockNbr;
    res = RES_OK;
    break;

  /* Get R/W sector size (WORD) */
  case GET_SECTOR_SIZE :
    BSP_SD_GetCardInfo(&CardInfo);
    *(WORD*)buff = CardInfo.LogBlockSize;
    res = RES_OK;
    break;

  /* Get erase block size in unit of sector (DWORD) */
  case GET_BLOCK_SIZE :
    BSP_SD_GetCardInfo(&CardInfo);
    *(DWORD*)buff = CardInfo.LogBlockSize / SD_DEFAULT_BLOCK_SIZE;
    res = RES_OK;
    break;

  default:
    res = RES_PARERR;
  }

  return res;
}
#endif /* _USE_IOCTL == 1 */

/* USER CODE BEGIN afterIoctlSection */
/* can be used to modify previous code / undefine following code / add new code */
/* USER CODE END afterIoctlSection */

/* USER CODE BEGIN callbackSection */
/* can be used to modify / following code or add new code */
/* USER CODE END callbackSection */
/**
  * @brief Tx Transfer completed callbacks
  * @param hsd: SD handle
  * @retval None
  */
void BSP_SD_WriteCpltCallback(void)
{

  WriteStatus = 1;
}

/**
  * @brief Rx Transfer completed callbacks
  * @param hsd: SD handle
  * @retval None
  */
void BSP_SD_ReadCpltCallback(void)
{
  ReadStatus = 1;
}

/* USER CODE BEGIN ErrorAbortCallbacks */
/*
==============================================================================================
  depending on the SD_HAL_Driver version, either the HAL_SD_ErrorCallback() or HAL_SD_AbortCallback()
  or both could be defined, activate the callbacks below when suitable and needed
==============================================================================================
void BSP_SD_AbortCallback(void)
{
}

void BSP_SD_ErrorCallback(void)
{
}
*/
/* USER CODE END ErrorAbortCallbacks */

/* USER CODE BEGIN lastSection */
/* A transfer error (CRC, timeout, IDMA) ends the wait at once instead of after SD_TIMEOUT (SD_waitTransfer aborts). */
void HAL_SD_ErrorCallback(SD_HandleTypeDef *hsd)
{
  (void)hsd;
  ReadStatus = 2;
  WriteStatus = 2;
}
/* USER CODE END lastSection */
