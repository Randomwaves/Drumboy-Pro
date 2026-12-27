#include "Controller.h"

#include "ff_gen_drv.h"

// FatFs driver table (ff_gen_drv.c): disk_initialize() runs the SD init only while is_initialized is 0
extern "C" Disk_drvTypeDef disk;

////////////////////////////////////////////////////////////////////////////////
/* Bootloader Record ---------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

// Fixed address at the end of sector 0 (linker region BOOTINFO), read by the application (GLOBAL · ABOUT).
extern "C" __attribute__((section(".boot_info"), used)) const BootInfo kBootInfo = {
    {'R', 'W', 'B', 'O', 'O', 'T', '\0', '\0'}, kBootVersionMajor, kBootVersionMinor, kBootBoard, {}};

////////////////////////////////////////////////////////////////////////////////
/* Lifecycle Functions -------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

Controller::Controller()
    : lcd(LANDSCAPE_1, WHITE, BLACK, FONT_07x09),
      dac(),
      sd(),

      sdBusy(false),
      sdInsertCheck(false),

      power(false),

      lcdTest(false),
      lcdOn(false) {
}

Controller::~Controller() {}

void Controller::initialize(uint32_t fault_) {
    /// @brief Boot: option bytes, update from the SD card, application check, jump.
    /// Review 2026-12-04 (Docs/review-2026-12-04.md): the application is started only when its vector table is
    /// valid and no interrupted update is pending; otherwise the bootloader waits for an update file.
    /// fault_: cause of the reset when the pass before ended in a fault (main.h BOOT_FAULT_x). It is shown and the
    /// update is skipped this time, so a file or card that causes it cannot keep the device from starting.

    // 1. BOOT STATUS INDICATOR
    LED0_ON;

    // 2. FAULT OF THE PASS BEFORE / 550 MHZ NEEDS CPUFREQ_BOOST
    if (fault_ != BOOT_FAULT_NONE) {
        lcd_open();
        lcd_drawFault(fault_, "  START ERROR  ", "UPDATE SKIPPED");
        HAL_Delay(4000);
        lcd.clearSdFirmwareAlert();
    } else {
        boot_checkCpuFreqBoost();
    }

    // 3. FIRMWARE UPDATE FLOW
    // An interrupted erase / write leaves the job file on the card: the application is then started only when the
    // whole of it is there (fw_jobPending).
    bool flashSuspect = false;
    const SdResult card = sd_initialize();
    if (card == SD_OK) {
        if (fault_ == BOOT_FAULT_NONE) updateFirmware();
        flashSuspect = fw_jobPending();
    } else if (card == SD_ERROR_FORMAT) {
        boot_showCardFormat();
    }

    // 4. NO VALID APPLICATION: STAY HERE UNTIL A CARD WITH AN UPDATE FILE IS INSERTED
    if (flashSuspect || !app_isValid()) boot_waitForFirmware(card);

    // 5. APPLICATION JUMP
    startApplication();
}

FwResult Controller::updateFirmware() {
    /// @brief Finds the newest update file on the mounted card, checks it, writes it to the application flash
    /// and reports the result. Returns FW_NONE when the card holds no update file.

    // 1. FILE DISCOVERY (highest valid version; an invalid file only when there is no valid one)
    char name[sizeof(sd.fileInfo.fname)] = "";
    FwHeader header;
    FwResult fwResult = fw_findFile(name, header);
    if (fwResult == FW_NONE) return FW_NONE;

    lcd_open();

    // 2. PAYLOAD INTO SDRAM + CRC + VECTOR TABLE (nothing is erased before these pass)
    if (fwResult == FW_OK) fwResult = fw_stage(name, header);

    // 3. (removed 2026-12-04, user decision: an update file equal to the installed application is written again, as
    //    the shipped bootloader does; FW_SAME / "FIRMWARE UP TO DATE" skipped it)

    // 4. FLASH PROGRAM
    if (fwResult == FW_OK) {
        lcd_drawFwFrame(true, "UPDATING FIRMWARE");

        lcd.setForeColor(GRAY_25);
        lcd.drawHLine(380, 365, 200);

        lcd.setForeColor(GREEN);
        lcd.setBackColor(BLACK);
        lcd.setFont(FONT_05x07);
        lcd.setAlignment(CENTER);
        char textVersion[16];
        snprintf(textVersion, sizeof(textVersion), "V%01u.%02u", header.versionMajor, header.versionMinor);
        lcd.drawText(textVersion, strlen(textVersion), 480, 338);

        fw_setJob(true, header);
        fwResult = fw_program(header);
        if (fwResult == FW_OK) {
            fw_setJob(false, header);
            lcd.setForeColor(GREEN);
            lcd.setBackColor(BLACK);
            for (uint8_t i = 0; i < 200; i++) {
                lcd.drawPixel(380 + i, 365);
                HAL_Delay(5);
            }
            HAL_Delay(500);
        }
        if (fwResult != FW_OK) {  // the error text replaces the version and the bar
            lcd.setForeColor(BLACK);
            lcd.fillRect(360, 330, 240, 70);
        }
    }

    // 5. RESULT FEEDBACK UI
    lcd_drawFwStatus(fwResult);

    // 6. FILE FINALIZATION
    // Installed (or already installed): every update file goes to the archive, so an older one cannot follow at the
    // next start. A file that failed a check before the erase is deleted. After a read error or a failure during
    // erase / write / verify the file stays for the next attempt.
    switch (fwResult) {
    case FW_OK:
        fw_archiveAll();
        break;

    case FW_ERROR:
    case FW_ERROR_FORMAT:
    case FW_ERROR_VERSION:
    case FW_ERROR_SIZE:
    case FW_ERROR_CRC:
    case FW_ERROR_IMAGE:
        f_unlink(name);
        break;

    default:
        break;
    }

    HAL_Delay(2500);
    lcd.clearSdFirmwareAlert();
    return fwResult;
}

void Controller::startApplication() {
    /// @brief Transfers execution to the application vector table entry point with a clean interrupt state.

    const uint32_t appStack = *(const volatile uint32_t*)FLASH_FIRMWARE_ADDRESS;
    const uint32_t appEntry = *(const volatile uint32_t*)(FLASH_FIRMWARE_ADDRESS + 4);

    // 1. INTERRUPT DISABLE + CLEANUP
    // No IRQ between the MSP update and the jump; nothing enabled or pending from the bootloader reaches the
    // application (EXTI lines of keys / encoders, timers, SDMMC).
    __disable_irq();
    boot_clearFault();
    SysTick->CTRL = 0;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    for (uint8_t i = 0; i < (sizeof(NVIC->ICER) / sizeof(NVIC->ICER[0])); i++) {
        NVIC->ICER[i] = 0xFFFFFFFF;
        NVIC->ICPR[i] = 0xFFFFFFFF;
    }
    EXTI_D1->PR1 = 0xFFFFFFFF;
    EXTI_D1->PR2 = 0xFFFFFFFF;
    EXTI_D1->PR3 = 0xFFFFFFFF;
    __DSB();
    __ISB();

    // 2. STACK POINTER UPDATE + JUMP
    __ASM volatile("msr msp, %0\n\tbx %1" : : "r"(appStack), "r"(appEntry));
    __builtin_unreachable();
}

////////////////////////////////////////////////////////////////////////////////
/* Boot Functions ------------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

void Controller::boot_checkCpuFreqBoost() {
    /// @brief The clock is 550 MHz, which the STM32H723 allows only with the option byte CPUFREQ_BOOST = 1.
    /// Sets it once on a device where it is 0 (shipped bootloaders never checked it).
#if defined(FLASH_OPTSR2_CPUFREQ_BOOST)
    if (READ_BIT(FLASH->OPTSR2_CUR, FLASH_OPTSR2_CPUFREQ_BOOST)) return;

    FLASH_OBProgramInitTypeDef ob = {};
    ob.OptionType = OPTIONBYTE_FREQ_BOOST;
    ob.FreqBoostState = OB_CPUFREQ_BOOST_ENABLE;

    HAL_FLASH_Unlock();
    HAL_FLASH_OB_Unlock();
    if (HAL_FLASHEx_OBProgram(&ob) == HAL_OK) HAL_FLASH_OB_Launch();
    HAL_FLASH_OB_Lock();
    HAL_FLASH_Lock();
#endif
}

bool Controller::image_vectorsValid(uint32_t stackPointer_, uint32_t resetVector_, uint32_t imageSize_) {
    /// @brief True when an initial stack pointer lies in DTCM or RAM_D1 and the reset handler (Thumb) lies inside
    /// an image of imageSize_ bytes at the application address.
    const bool stackOk = ((stackPointer_ > 0x20000000) && (stackPointer_ <= 0x20020000)) ||
                         ((stackPointer_ > 0x24000000) && (stackPointer_ <= 0x24050000));
    const bool resetOk = (resetVector_ & 1) && (resetVector_ > FLASH_FIRMWARE_ADDRESS) &&
                         (resetVector_ < FLASH_FIRMWARE_ADDRESS + imageSize_);
    return stackOk && resetOk;
}

// Reads of application flash that may hold ECC double errors (power lost during an erase / write): such a read is a bus
// fault. With BFHFNMIGN and FAULTMASK the core ignores it, and end() reports it. Interrupts are off meanwhile.
class FlashReadGuard {
   private:
    uint32_t ccr;
    uint32_t faultmask;

   public:
    FlashReadGuard() : ccr(SCB->CCR), faultmask(__get_FAULTMASK()) {
        FLASH->CCR1 = FLASH_CCR_CLR_SNECCERR | FLASH_CCR_CLR_DBECCERR;
        __set_FAULTMASK(1);
        SCB->CCR = ccr | SCB_CCR_BFHFNMIGN_Msk;
        SCB->CFSR = SCB_CFSR_BUSFAULTSR_Msk;  // write 1 to clear
        __DSB();
        __ISB();
    }
    bool end() {
        /// @brief Back to normal fault handling; true when every read since the constructor was good.
        __DSB();
        __ISB();
        const bool good = !(SCB->CFSR & SCB_CFSR_BUSFAULTSR_Msk) && !(FLASH->SR1 & FLASH_SR_DBECCERR);
        SCB->CFSR = SCB_CFSR_BUSFAULTSR_Msk;
        FLASH->CCR1 = FLASH_CCR_CLR_SNECCERR | FLASH_CCR_CLR_DBECCERR;
        SCB->CCR = ccr;
        __DSB();
        __ISB();
        __set_FAULTMASK(faultmask);
        return good;
    }
};

bool Controller::app_isValid() {
    /// @brief The application vector table is written last by fw_program(), so a valid one means the last write
    /// finished (erased flash reads 0xFFFFFFFF; a half-erased one can have ECC errors: not valid).
    FlashReadGuard guard;
    const uint32_t stackPointer = *(const volatile uint32_t*)FLASH_FIRMWARE_ADDRESS;
    const uint32_t resetVector = *(const volatile uint32_t*)(FLASH_FIRMWARE_ADDRESS + 4);
    if (!guard.end()) return false;
    return image_vectorsValid(stackPointer, resetVector, kFlashAppSize);
}

void Controller::boot_waitForFirmware(SdResult cardResult_) {
    /// @brief No usable application: shows NO FIRMWARE and tries an update each time a card is inserted, until
    /// one installs a valid application. Never returns otherwise.
    lcd_open();
    bool cardPresent = (sd_detect() == SD_OK);
    // the card was mounted before this call; a mounted one without a usable update file: "REINSERT ..."
    SdResult card = cardPresent ? cardResult_ : SD_ERROR_DETECT;
    lcd_drawNoFirmware(card);
    boot_clearFault();

    while (true) {
        HAL_Delay(100);
        const bool cardNow = (sd_detect() == SD_OK);
        if (cardNow == cardPresent) continue;
        cardPresent = cardNow;
        card = SD_ERROR_DETECT;
        if (cardPresent) {
            HAL_Delay(250);  // contacts settle after the insertion
            sd_release();
            lcd.clearSdFirmwareAlert();
            card = sd_initialize();
            if (card == SD_OK) {
                updateFirmware();
                // also without an update file: the card with the job file of a finished update frees the application
                if (!fw_jobPending() && app_isValid()) return;
            }
        }
        lcd_drawNoFirmware(card);
    }
}

void Controller::boot_showInitFault(uint32_t fault_) {
    /// @brief A clock or peripheral did not start (hardware): shows it and stays here. Runs before the clock setup, on
    /// the internal oscillator; needs only the GPIOs.
    LED0_ON;
    lcd_open();
    lcd_drawFault(fault_, "HARDWARE ERROR", "SWITCH OFF AND ON");
    while (true) {
    }
}

void Controller::boot_showCardFormat() {
    /// @brief The card has no FAT file system (e.g. exFAT): an update file on it cannot be seen. It was passed silently.
    lcd_open();
    lcd_drawFwFrame(false, " SD CARD FORMAT ");
    lcd.setFont(FONT_05x07);
    lcd.drawText("FORMAT SD CARD AS FAT32", 23, 480, 360);
    HAL_Delay(2500);
    lcd.clearSdFirmwareAlert();
}

////////////////////////////////////////////////////////////////////////////////
/* Update File Functions -----------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

FwResult Controller::fw_readHeader(const char* name_, FwHeader& header_) {
    /// @brief Reads and checks the 36-byte header of an update file (title, version, size).
    FwResult result = FW_ERROR_FORMAT;
    if (f_open(&sd.file, name_, FA_READ) != FR_OK) return FW_ERROR_READ;

    uint8_t data[kFwHeaderSize];
    UINT bytesRead = 0;
    if (f_read(&sd.file, data, kFwHeaderSize, &bytesRead) != FR_OK) {
        result = FW_ERROR_READ;  // card error: the file is kept
    } else if ((bytesRead == kFwHeaderSize) && (memcmp(data, kFwHeaderTitle, 24) == 0)) {
        memcpy(&header_.versionMajor, &data[24], 2);
        memcpy(&header_.versionMinor, &data[26], 2);
        memcpy(&header_.firmwareSize, &data[28], 4);
        memcpy(&header_.crc, &data[32], 4);
        const uint32_t fileSize = f_size(&sd.file);

        if ((header_.versionMajor >= 10) || (header_.versionMinor >= 100)) {
            result = FW_ERROR_VERSION;
        } else if ((header_.firmwareSize == 0) || (header_.firmwareSize > kFlashAppSize) ||
                   ((header_.firmwareSize + kFwHeaderSize) != fileSize)) {
            result = FW_ERROR_SIZE;
        } else {
            result = FW_OK;
        }
    }
    f_close(&sd.file);
    return result;
}

FwResult Controller::fw_findFile(char* name_, FwHeader& header_) {
    /// @brief Picks the update file to install: the highest valid version; when no file is valid, the first one
    /// (its error is shown and it is deleted). FW_NONE when the card holds no update file.
    bool found = false;
    bool valid = false;
    uint32_t bestRank = 0;
    FwResult bestResult = FW_NONE;

    FRESULT fr = f_findfirst(&sd.dir, &sd.fileInfo, "", kFwFilePattern);
    while ((fr == FR_OK) && (sd.fileInfo.fname[0] != '\0')) {
        if (!(sd.fileInfo.fattrib & AM_DIR)) {
            char candidate[sizeof(sd.fileInfo.fname)];
            strcpy(candidate, sd.fileInfo.fname);
            FwHeader header;
            const FwResult result = fw_readHeader(candidate, header);
            const uint32_t rank = header.versionMajor * 100u + header.versionMinor;
            if (!found || ((result == FW_OK) && (!valid || (rank > bestRank)))) {
                strcpy(name_, candidate);
                header_ = header;
                bestResult = result;
                found = true;
                if (result == FW_OK) {
                    valid = true;
                    bestRank = rank;
                }
            }
        }
        fr = f_findnext(&sd.dir, &sd.fileInfo);
    }
    f_closedir(&sd.dir);
    return bestResult;
}

FwResult Controller::fw_stage(const char* name_, const FwHeader& header_) {
    /// @brief Copies the payload into SDRAM (every read checked), then checks its CRC and vector table.
    if (f_open(&sd.file, name_, FA_READ) != FR_OK) return FW_ERROR_READ;

    FwResult result = FW_OK;
    uint8_t* const staging = (uint8_t*)RAM_FIRMWARE_ADDRESS;
    const uint32_t chunk = 10240;
    if (f_lseek(&sd.file, kFwHeaderSize) != FR_OK) result = FW_ERROR_READ;
    for (uint32_t offset = 0; (result == FW_OK) && (offset < header_.firmwareSize); offset += chunk) {
        const uint32_t length = ((header_.firmwareSize - offset) < chunk) ? (header_.firmwareSize - offset) : chunk;
        UINT bytesRead = 0;
        if ((f_read(&sd.file, staging + offset, length, &bytesRead) != FR_OK) || (bytesRead != length)) {
            result = FW_ERROR_READ;
        }
    }
    f_close(&sd.file);
    if (result != FW_OK) return result;

    if (crc_update(0, staging, header_.firmwareSize) != header_.crc) return FW_ERROR_CRC;

    uint32_t stackPointer;
    uint32_t resetVector;
    memcpy(&stackPointer, staging, 4);
    memcpy(&resetVector, staging + 4, 4);
    if ((header_.firmwareSize < 8) || !image_vectorsValid(stackPointer, resetVector, header_.firmwareSize)) {
        return FW_ERROR_IMAGE;
    }
    return FW_OK;
}

FwResult Controller::fw_program(const FwHeader& header_) {
    /// @brief Erases the sectors the payload needs and writes it in whole flash words: everything after the first
    /// flash word first, the vector table (first flash word) last, so the application only looks valid once the
    /// write is complete. Verified by CRC; a failed attempt is repeated once.
    uint8_t* const staging = (uint8_t*)RAM_FIRMWARE_ADDRESS;
    const uint32_t byteSize = (header_.firmwareSize + kFlashWordBytes - 1) / kFlashWordBytes * kFlashWordBytes;
    for (uint32_t i = header_.firmwareSize; i < byteSize; i++) staging[i] = 0xFF;  // pad like erased flash

    const uint32_t flashWordWords = kFlashWordBytes / 4;
    FwResult result = FW_ERROR;
    for (uint8_t attempt = 0; attempt < kFwProgramAttempts; attempt++) {
        if (flash_eraseRange(FLASH_FIRMWARE_ADDRESS, byteSize) != 0) {
            result = FW_ERROR_ERASE;
            continue;
        }
        if ((flash_writeData(FLASH_FIRMWARE_ADDRESS + kFlashWordBytes, (const uint32_t*)(staging + kFlashWordBytes),
                             (byteSize - kFlashWordBytes) / 4) != 0) ||
            (flash_writeData(FLASH_FIRMWARE_ADDRESS, (const uint32_t*)staging, flashWordWords) != 0)) {
            result = FW_ERROR_WRITE;
            continue;
        }
        if (!crc_flashMatches(header_)) {
            result = FW_ERROR_VERIFY;
            continue;
        }
        return FW_OK;
    }
    // Both attempts failed: the vector table may already be written. Erase the first application sector, so the
    // application is invalid without the card too (no jump into a half-verified image).
    flash_eraseRange(FLASH_FIRMWARE_ADDRESS, kFlashWordBytes);
    return result;
}

void Controller::fw_archiveAll() {
    /// @brief Moves every update file of the card root into the archive folder (emptied first). A file that
    /// cannot be moved is deleted, so it is not installed again at the next start.
    sd_deleteDirectory(kFwArchiveFolder);
    sd_createDirectory("System");
    sd_createDirectory(kFwArchiveFolder);

    for (uint8_t guard = 0; guard < 32; guard++) {
        FRESULT fr = f_findfirst(&sd.dir, &sd.fileInfo, "", kFwFilePattern);
        while ((fr == FR_OK) && (sd.fileInfo.fname[0] != '\0') && (sd.fileInfo.fattrib & AM_DIR)) {
            fr = f_findnext(&sd.dir, &sd.fileInfo);
        }
        f_closedir(&sd.dir);
        if ((fr != FR_OK) || (sd.fileInfo.fname[0] == '\0')) return;

        char source[sizeof(sd.fileInfo.fname)];
        strcpy(source, sd.fileInfo.fname);
        char target[sizeof(kFwArchiveFolder) + 1 + sizeof(sd.fileInfo.fname)];
        snprintf(target, sizeof(target), "%s/%s", kFwArchiveFolder, source);
        if (f_rename(source, target) != FR_OK) {
            f_chmod(source, 0, AM_RDO);  // a read-only file is not deleted otherwise: it was installed at every start
            f_unlink(source);
        }
    }
}

const uint8_t kJobSize = 28;

static void fw_jobContent(uint8_t (&content_)[kJobSize], const FwHeader& header_) {
    // "RWJOB" + the 96-bit device UID (a card with a job file of another device does not block this one) + size and
    // CRC-32 of the payload being written
    memcpy(content_, "RWJOB", 5);
    const uint32_t uid[3] = {HAL_GetUIDw0(), HAL_GetUIDw1(), HAL_GetUIDw2()};
    memcpy(&content_[5], uid, 12);
    content_[17] = content_[18] = content_[19] = 0;
    memcpy(&content_[20], &header_.firmwareSize, 4);
    memcpy(&content_[24], &header_.crc, 4);
}

bool Controller::fw_jobPending() {
    /// @brief True while this device's job file of an unfinished erase / write is on the card. A job file that could not
    /// be removed after a finished write does not count: the flash then holds exactly the payload named in it.
    FIL job;
    if (f_open(&job, kFwJobFile, FA_READ) != FR_OK) return false;
    uint8_t expected[kJobSize];
    uint8_t content[kJobSize] = {};
    UINT bytesRead = 0;
    const bool read = (f_read(&job, content, sizeof(content), &bytesRead) == FR_OK) && (bytesRead == sizeof(content));
    f_close(&job);
    if (!read) return false;

    FwHeader header;
    memcpy(&header.firmwareSize, &content[20], 4);
    memcpy(&header.crc, &content[24], 4);
    fw_jobContent(expected, header);
    if (memcmp(content, expected, sizeof(content)) != 0) return false;

    if ((header.firmwareSize > 0) && (header.firmwareSize <= kFlashAppSize) && crc_flashMatches(header) && app_isValid()) {
        fw_setJob(false, header);
        return false;
    }
    return true;
}

bool Controller::fw_setJob(bool active_, const FwHeader& header_) {
    /// @brief Creates the job file before the flash is erased and removes it after a verified write. Returns false
    /// when the card could not be written (the update still runs: the vector table written last protects it).
    if (active_) {
        sd_createDirectory("System");
        FIL job;
        if (f_open(&job, kFwJobFile, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
        uint8_t content[kJobSize];
        UINT written = 0;
        fw_jobContent(content, header_);
        bool ok = (f_write(&job, content, sizeof(content), &written) == FR_OK) && (written == sizeof(content));
        ok = (f_close(&job) == FR_OK) && ok;
        return ok;
    }
    if (f_unlink(kFwJobFile) == FR_OK) return true;
    // Not removable: empty it instead (an empty job file is not pending)
    FIL job;
    if (f_open(&job, kFwJobFile, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    return (f_close(&job) == FR_OK);
}

////////////////////////////////////////////////////////////////////////////////
/* Crc Functions ---------------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

uint32_t Controller::crc_update(uint32_t initial, const void *buf, uint32_t len) {
    // 1. CRC-32 (zlib/ISO-3309 polynomial) over an arbitrary buffer.
    // Pass initial=0 for a standalone checksum, or a prior return value to continue across chunks.
    uint32_t c = initial ^ 0xFFFFFFFF;
    const uint8_t *u = static_cast<const uint8_t *>(buf);
    for (uint32_t i = 0; i < len; ++i) {
        c = kCrcTable[(c ^ u[i]) & 0xFF] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFF;
}

bool Controller::crc_flashMatches(const FwHeader& header_) {
    /// @brief True when the application flash holds the payload of header_ (an ECC error counts as a mismatch).
    FlashReadGuard guard;
    const uint32_t crc = crc_update(0, (const void*)FLASH_FIRMWARE_ADDRESS, header_.firmwareSize);
    return guard.end() && (crc == header_.crc);
}

////////////////////////////////////////////////////////////////////////////////
/* Flash Functions -----------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

uint32_t Controller::flash_getSector(uint32_t address) {
    // 1. ADDRESS-TO-SECTOR MAPPING
    // Resolve STM32H7 flash sector from absolute address.
    uint32_t sector = 0;

    if ((address >= 0x08000000) && (address < 0x08020000)) {
        sector = FLASH_SECTOR_0;
    }

    else if ((address >= 0x08020000) && (address < 0x08040000)) {
        sector = FLASH_SECTOR_1;
    }

    else if ((address >= 0x08040000) && (address < 0x08060000)) {
        sector = FLASH_SECTOR_2;
    }

    else if ((address >= 0x08060000) && (address < 0x08080000)) {
        sector = FLASH_SECTOR_3;
    }

    else if ((address >= 0x08080000) && (address < 0x080A0000)) {
        sector = FLASH_SECTOR_4;
    }

    else if ((address >= 0x080A0000) && (address < 0x080C0000)) {
        sector = FLASH_SECTOR_5;
    }

    else if ((address >= 0x080C0000) && (address < 0x080E0000)) {
        sector = FLASH_SECTOR_6;
    }

    else if ((address >= 0x080E0000) && (address < 0x08100000)) {
        sector = FLASH_SECTOR_7;
    }

    return sector;
}

uint32_t Controller::flash_eraseRange(uint32_t startAddress, uint32_t byteSize) {
    // 1. RANGE CHECK
    // Only application sectors (1-7); the last byte, not the first one after the range, picks the last sector
    // (the 2026-07-27 bootloader erased nothing for payloads of 917,468 B or more).
    if ((byteSize == 0) || (startAddress < FLASH_FIRMWARE_ADDRESS) || (startAddress + byteSize > kFlashAppEnd)) {
        return HAL_FLASH_ERROR_PGS;
    }
    const uint32_t startSector = flash_getSector(startAddress);
    const uint32_t endSector = flash_getSector(startAddress + byteSize - 1);
    if ((startSector == FLASH_SECTOR_0) || (endSector < startSector)) return HAL_FLASH_ERROR_PGS;

    // 2. ERASE DESCRIPTOR SETUP
    FLASH_EraseInitTypeDef eraseInit = {};
    uint32_t sectorError = 0;
    eraseInit.TypeErase = FLASH_TYPEERASE_SECTORS;
    eraseInit.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    eraseInit.Banks = FLASH_BANK_1;
    eraseInit.Sector = startSector;
    eraseInit.NbSectors = (endSector - startSector) + 1;

    // 3. FLASH UNLOCK + ERASE + RELOCK
    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG_BANK1(FLASH_FLAG_ALL_ERRORS_BANK1);
    uint32_t error = 0;
    if (HAL_FLASHEx_Erase(&eraseInit, &sectorError) != HAL_OK) {
        error = HAL_FLASH_GetError();
        if (error == 0) error = HAL_FLASH_ERROR_PGS;
    }
    HAL_FLASH_Lock();
    return error;
}

uint32_t Controller::flash_writeData(uint32_t startSectorAddress, const uint32_t *data, uint32_t wordSize) {
    // 1. PROGRAM STRIDE SETUP
    // 256 bits for STM32H72x/3X devices (8x 32-bit words); wordSize is rounded up to whole flash words (the
    // caller pads the source).
    const uint32_t flashWord = 8;

    // 2. FLASHWORD PROGRAM LOOP
    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG_BANK1(FLASH_FLAG_ALL_ERRORS_BANK1);

    for (uint32_t sofar = 0; sofar < wordSize; sofar += flashWord) {
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD, startSectorAddress, (uint32_t)&data[sofar]) != HAL_OK) {
            uint32_t error = HAL_FLASH_GetError();
            HAL_FLASH_Lock();
            return (error != 0) ? error : HAL_FLASH_ERROR_PGS;
        }
        startSectorAddress += 4 * flashWord;
    }

    // 3. FLASH RELOCK
    HAL_FLASH_Lock();
    return 0;
}

void Controller::flash_readData(uint32_t StartSectorAddress, uint32_t *data, uint32_t wordSize) {
    // 1. LINEAR READBACK LOOP
    // Copy word-by-word from flash to destination buffer.
    for (uint32_t i = 0; i < wordSize; i++) {
        *data++ = *(__IO uint32_t *)StartSectorAddress;
        StartSectorAddress += 4;
    }
}

////////////////////////////////////////////////////////////////////////////////
/* Dac Functions -------------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

void Controller::dac_initialize() {
    // 1. DAC INITIALIZATION
    // Initialize audio output peripheral.
    dac.initialize();
}

////////////////////////////////////////////////////////////////////////////////
/* Sd Functions --------------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

SdResult Controller::sd_initialize() {
    // 1. SDMMC CONFIGURATION
    // Same settings as MX_SDMMC2_SD_Init() (sdmmc.c), without its HAL_SD_Init() call: that one ends in
    // Error_Handler() (endless loop) when the card does not answer, so a bad card stopped the device from starting.
    // HAL_SD_Init() runs from the FatFs mount (BSP_SD_Init) and may fail here.
    hsd2.Instance = SDMMC2;
    hsd2.Init.ClockEdge = SDMMC_CLOCK_EDGE_RISING;
    hsd2.Init.ClockPowerSave = SDMMC_CLOCK_POWER_SAVE_DISABLE;
    hsd2.Init.BusWide = SDMMC_BUS_WIDE_4B;
    hsd2.Init.HardwareFlowControl = SDMMC_HARDWARE_FLOW_CONTROL_DISABLE;
    hsd2.Init.ClockDiv = 32;
    if (sd_detect() != SD_OK) return SD_ERROR_DETECT;

    // 2. MOUNT WITH RETRIES (3 attempts, 250 ms apart, like the application)
    // Only a card that did not answer is tried again; a card without a FAT file system (e.g. exFAT) is not.
    SdResult result = SD_ERROR_MOUNT;
    for (uint8_t attempt = 0; attempt < 3; attempt++) {
        if (attempt > 0) {
            sd_release();
            HAL_Delay(250);
        }
        const FRESULT fr = f_mount(&sd.fs, SDPath, 1);
        if (fr == FR_OK) return SD_OK;
        if (fr == FR_NO_FILESYSTEM) result = SD_ERROR_FORMAT;
        if ((fr != FR_NOT_READY) && (fr != FR_DISK_ERR)) break;
    }
    sd_release();
    return result;
}

void Controller::sd_release() {
    // 1. UNMOUNT + SDMMC RESET
    // Before a new attempt or a new card.
    // The FatFs driver flag is cleared too, so the next mount runs BSP_SD_Init() (HAL_SD_Init) again.
    f_mount(nullptr, SDPath, 0);
    disk.is_initialized[0] = 0;
    if (hsd2.Instance != nullptr) HAL_SD_DeInit(&hsd2);
}

SdResult Controller::sd_detect() {
    // 1. CARD-DETECT PIN READ
    // Translate hardware detect level to SdResult.
    SdResult sdResult;
    (HAL_GPIO_ReadPin(SDMMC2_DETECT_GPIO_Port, SDMMC2_DETECT_Pin)) ? sdResult = SD_ERROR : sdResult = SD_OK;
    return sdResult;
}

SdResult Controller::sd_mount() {
    // 1. FILESYSTEM MOUNT
    // Mount FATFS at SDPath.
    SdResult sdResult;
    (f_mount(&sd.fs, SDPath, 0) == FR_OK) ? sdResult = SD_OK : sdResult = SD_ERROR;
    return sdResult;
}

SdResult Controller::sd_unmount() {
    // 1. FILESYSTEM UNMOUNT
    // Unmount FATFS from SDPath.
    SdResult sdResult;
    (f_mount(0, SDPath, 0) == FR_OK) ? sdResult = SD_OK : sdResult = SD_ERROR;
    return sdResult;
}

SdResult Controller::sd_getSpace() {
    // 1. CAPACITY QUERY
    // Compute total/free/used size from FAT cluster data.
    SdResult sdResult;
    FATFS *fs_ptr = &sd.fs;
    uint32_t freeCluster;
    if (f_getfree(SDPath, (DWORD *)&freeCluster, &fs_ptr) == FR_OK) {
        uint32_t totalBlocks = (sd.fs.n_fatent - 2) * sd.fs.csize;
        uint32_t freeBlocks = freeCluster * sd.fs.csize;
        sd.totalSpace = totalBlocks / 2000;
        sd.freeSpace = freeBlocks / 2000;
        sd.usedSpace = sd.totalSpace - sd.freeSpace;
        sdResult = SD_OK;
    } else {
        sd.totalSpace = 0;
        sd.freeSpace = 0;
        sd.usedSpace = 0;
        sdResult = SD_ERROR;
    }
    return sdResult;
}

SdResult Controller::sd_checkFileExist(const char *fileAddress) {
    // 1. FILE TYPE CHECK
    // Verify path exists and is not a directory.
    SdResult sdResult;
    if ((f_stat(fileAddress, &sd.fileInfo) == FR_OK) && ((sd.fileInfo.fattrib & AM_DIR) == false)) {
        sdResult = SD_OK;
    } else {
        sdResult = SD_ERROR;
    }
    return sdResult;
}

SdResult Controller::sd_checkFolderExist(const char *folderAddress) {
    // 1. DIRECTORY TYPE CHECK
    // Verify path exists and is a directory.
    SdResult sdResult;
    if ((f_stat(folderAddress, &sd.fileInfo) == FR_OK) && (sd.fileInfo.fattrib & AM_DIR)) {
        sdResult = SD_OK;
    } else {
        sdResult = SD_ERROR;
    }
    return sdResult;
}

FRESULT Controller::sd_createDirectory(const char *path) {
    // 1. MKDIR WRAPPER
    // Create directory at the given path.
    FRESULT res;
    res = f_mkdir(path);
    return res;
}

FRESULT Controller::sd_deleteDirectory(const char *path) {
    // 1. RECURSIVE DELETE WALK
    // Delete all files/subdirs, then remove the root directory.
    FRESULT res;
    DIR dir;
    FILINFO fileInfo;
    char file[64] = "";
    bool listFile = true;

    res = f_opendir(&dir, path);

    while (listFile) {
        res = f_readdir(&dir, &fileInfo);
        if ((res == FR_OK) && (fileInfo.fname[0] != 0)) {
            // a path that does not fit is left alone (it was written past the buffer)
            if (snprintf(file, sizeof(file), "%s/%s", path, fileInfo.fname) >= (int)sizeof(file)) continue;
            (fileInfo.fattrib & AM_DIR) ? sd_deleteDirectory(file) : f_unlink(file);
        } else {
            listFile = false;
        }
    }

    f_closedir(&dir);
    f_unlink(path);
    return res;
}

////////////////////////////////////////////////////////////////////////////////
/* Lcd Functions -------------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

void Controller::lcd_initialize() {
    // 1. LCD CORE INIT
    // Initialize display controller and bus state.
    lcd.initialize();
}

void Controller::lcd_open() {
    // 1. LCD ON ONCE
    // The LCD stays off on a normal start (the application initialises it).
    if (lcdOn) return;
    lcd.initialize();
    lcd.displayOn();
    HAL_Delay(500);
    lcdOn = true;
}

void Controller::lcd_drawFwFrame(bool ok_, const char* title_) {
    // 1. ALERT ICON + FRAMED TITLE
    // GREEN while updating / after success, RED for errors.
    lcd.drawSdFirmwareAlert(ok_);
    lcd.setForeColor(ok_ ? GREEN : RED);
    lcd.setBackColor(BLACK);
    lcd.setFont(FONT_07x09);
    lcd.setAlignment(CENTER);
    const uint16_t xPos = 380;
    const uint16_t yPos = 412;
    lcd.drawHLine(xPos, yPos, 200);
    lcd.drawHLine(xPos, yPos + 24, 200);
    lcd.drawHalfCircle(xPos - 1, yPos + 12, 12, 1);
    lcd.drawHalfCircle(xPos + 200, yPos + 12, 12, 3);
    lcd.drawText(title_, strlen(title_), 480, 420);
}

void Controller::lcd_drawFwStatus(FwResult result_) {
    // 1. RESULT TEXT
    if (result_ == FW_OK) {
        lcd.setForeColor(GREEN);
        lcd.setBackColor(BLACK);
        lcd.setFont(FONT_07x09);
        lcd.setAlignment(CENTER);
        lcd.drawText(" FIRMWARE UPDATED ", 18, 480, 420);
        return;
    }

    // 2. ERROR TEXT + REASON
    lcd_drawFwFrame(false, "  FIRMWARE ERROR  ");
    const char* reason = "FORMAT-CHECK";
    switch (result_) {
    case FW_ERROR_VERSION: reason = "VERSION-CHECK"; break;
    case FW_ERROR_SIZE: reason = "SIZE-CHECK"; break;
    case FW_ERROR_CRC: reason = "CRC-CHECK"; break;
    case FW_ERROR_VERIFY: reason = "VERIFY-CHECK"; break;
    case FW_ERROR_READ: reason = "READ-CHECK"; break;
    case FW_ERROR_IMAGE: reason = "IMAGE-CHECK"; break;
    case FW_ERROR_ERASE: reason = "ERASE-CHECK"; break;
    case FW_ERROR_WRITE: reason = "WRITE-CHECK"; break;
    default: break;
    }
    lcd.setFont(FONT_05x07);
    lcd.drawText(reason, strlen(reason), 480, 360);
}

void Controller::lcd_drawNoFirmware(SdResult card_) {
    // 1. NO APPLICATION SCREEN
    // The update file stays on the card after a failed write, so reinserting the card retries it.
    lcd.clearSdFirmwareAlert();
    lcd_drawFwFrame(false, "   NO FIRMWARE   ");
    lcd.setForeColor(RED);
    lcd.setBackColor(BLACK);
    lcd.setFont(FONT_05x07);
    lcd.setAlignment(CENTER);
    const char* hint = "REINSERT SD CARD WITH UPDATE FILE";
    if (card_ == SD_ERROR_DETECT) hint = "INSERT SD CARD WITH UPDATE FILE";
    if (card_ == SD_ERROR_FORMAT) hint = "FORMAT SD CARD AS FAT32";
    if (card_ == SD_ERROR_MOUNT) hint = "SD CARD ERROR, TRY ANOTHER CARD";
    lcd.drawText(hint, strlen(hint), 480, 360);
}

void Controller::lcd_drawFault(uint32_t fault_, const char* title_, const char* hint_) {
    // 1. FAULT SCREEN
    // Cause of the last reset (main.h BOOT_FAULT_x) and what follows.
    static const char* const text[] = {"", "NMI / CLOCK", "HARD FAULT", "MEMORY FAULT", "BUS FAULT", "USAGE FAULT", "CLOCK / PERIPHERAL"};
    const char* cause = (fault_ < (sizeof(text) / sizeof(text[0]))) ? text[fault_] : "";
    lcd_drawFwFrame(false, title_);
    lcd.setForeColor(RED);
    lcd.setBackColor(BLACK);
    lcd.setFont(FONT_05x07);
    lcd.setAlignment(CENTER);
    lcd.drawText(cause, strlen(cause), 480, 348);
    lcd.drawText(hint_, strlen(hint_), 480, 366);
}
