#ifndef __CONTROLLER_H
#define __CONTROLLER_H

#include <cctype>

#include "Dac.h"
#include "Global.h"
#include "Lcd.h"
#include "fatfs.h"
#include "main.h"
#include "sdmmc.h"
#include "stm32h7xx_hal.h"
#include "string.h"

// clang-format off

/* Firmware Buffers --------------------------------------- */

extern "C" uint8_t dataSd[1024];
extern "C" uint8_t dataFlash[1024];

class Controller {
   private:

    /* Internal Flags --------------------------------------- */

    bool sdBusy;
    bool sdInsertCheck;

    bool power;
    bool lcdTest;
    bool lcdOn;

   public:

    /* Lifecycle -------------------------------------------- */

    Controller();
    ~Controller();

    /* Hardware Peripherals --------------------------------- */

    Lcd lcd;
    Dac dac;
    Sd sd;

    /* State Accessors (Getters/Setters) -------------------- */

    bool getPower() { return power; }
    void setPower(bool power_) { power = power_; }

    bool getLcdTest() { return lcdTest; }
    void setLcdTest(bool test_) { lcdTest = test_; }

    void initialize(uint32_t fault_);
    FwResult updateFirmware();
    void startApplication();

    /* Boot Functions --------------------------------------- */

    void boot_checkCpuFreqBoost();
    void boot_waitForFirmware(SdResult cardResult_);
    void boot_showInitFault(uint32_t fault_) __attribute__((noreturn));
    void boot_showCardFormat();
    bool app_isValid();
    static bool image_vectorsValid(uint32_t stackPointer_, uint32_t resetVector_, uint32_t imageSize_);

    /* Update File Functions -------------------------------- */

    FwResult fw_readHeader(const char* name_, FwHeader& header_);
    FwResult fw_findFile(char* name_, FwHeader& header_);
    FwResult fw_stage(const char* name_, const FwHeader& header_);
    FwResult fw_program(const FwHeader& header_);
    void fw_archiveAll();
    bool fw_jobPending();
    bool fw_setJob(bool active_, const FwHeader& header_);

    /* Crc Functions ------------------------------------------ */

    uint32_t crc_update(uint32_t initial, const void* buf, uint32_t len);
    bool crc_flashMatches(const FwHeader& header_);

    /* Flash Functions -------------------------------------- */

    uint32_t flash_getSector(uint32_t address);
    uint32_t flash_eraseRange(uint32_t startAddress, uint32_t byteSize);
    uint32_t flash_writeData(uint32_t StartSectorAddress, const uint32_t* data, uint32_t wordSize);
    void flash_readData(uint32_t StartSectorAddress, uint32_t* data, uint32_t wordSize);

    /* Dac Functions ---------------------------------------- */

    void dac_initialize();

    /* Sd Functions ----------------------------------------- */

    SdResult sd_initialize();
    void sd_release();
    SdResult sd_detect();
    SdResult sd_mount();
    SdResult sd_unmount();
    SdResult sd_getSpace();
    SdResult sd_checkFileExist(const char* fileAddress);
    SdResult sd_checkFolderExist(const char* folderAddress);
    FRESULT sd_createDirectory(const char* path);
    FRESULT sd_deleteDirectory(const char* path);

    /* Lcd Functions ---------------------------------------- */

    void lcd_initialize();
    void lcd_open();
    void lcd_drawFwFrame(bool ok_, const char* title_);
    void lcd_drawFwStatus(FwResult result_);
    void lcd_drawNoFirmware(SdResult card_);
    void lcd_drawFault(uint32_t fault_, const char* title_, const char* hint_);

    /* Interrupt Functions ---------------------------------- */

    void interruptSd();

    /* Debug Functions -------------------------------------- */

    void check(int32_t num_, uint8_t line_) {
        lcd.setAlignment(LEFT);
        lcd.setFont(FONT_05x07);
        lcd.setForeColor(WHITE);
        lcd.setBackColor(BLACK);
        lcd.drawNumber(num_, 8, 30, 30 + (line_ * 10));
    }

    void test();
};

// clang-format on

#endif
