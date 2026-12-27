#include "main.h"

#include "Controller.h"
#include "bdma.h"
#include "dma.h"
#include "fatfs.h"
#include "fmc.h"
#include "gpio.h"
#include "i2c.h"
#include "i2s.h"
#include "sdmmc.h"
#include "tim.h"

/* Extern Function Declarations ---------------------------------- */

extern "C" void SystemClock_Config();
extern "C" void PeriphCommonClock_Config();
extern "C" void System_Initialize();
extern "C" void Sdram_Initialize();

/* Boot Buffers -------------------------------------------------- */

uint8_t dataSd[1024];
uint8_t dataFlash[1024];

/* Global Controller Instance ------------------------------------ */

Controller controller;

/* Bootloader Fault Record --------------------------------------- */

// Last 32 bytes of the DTCM: the linker script places nothing there and a software reset keeps it.
struct FaultRecord {
    uint32_t magic;
    uint32_t code;        // BOOT_FAULT_x, 0 = none
    uint32_t duringInit;  // 1: clocks / peripherals were not running yet
    uint32_t count;       // faults in a row since the bootloader last ran through
    uint32_t check;       // ~(magic ^ code ^ duringInit ^ count)
    uint32_t flush[3];    // written last: a reset drops the last write to each half of the DTCM
};
static volatile FaultRecord* const faultRecord = (volatile FaultRecord*)0x2001FFE0;
static const uint32_t kFaultMagic = 0x52574654;
static const uint32_t kFaultMaxCount = 3;
static volatile uint32_t initRunning = 1;

static void fault_write(uint32_t code, uint32_t duringInit, uint32_t count) {
    faultRecord->magic = kFaultMagic;
    faultRecord->code = code;
    faultRecord->duringInit = duringInit;
    faultRecord->count = count;
    faultRecord->check = ~(kFaultMagic ^ code ^ duringInit ^ count);
    __DSB();
    for (uint8_t i = 0; i < 3; i++) faultRecord->flush[i] = 0;
    __DSB();
}

extern "C" void boot_fault(uint32_t code) {
    // Called from the fault handlers, so nothing here may need an interrupt or the clock setup.
    __disable_irq();
    if (CoreDebug->DHCSR & CoreDebug_DHCSR_C_DEBUGEN_Msk) __BKPT(0);  // debugger: stop where it happened

    // boot_takeFault() wrote the record at the start of this pass, so it can be read
    const uint32_t count = faultRecord->count + 1;
    if (count <= kFaultMaxCount) {
        fault_write(code, initRunning, count);
        NVIC_SystemReset();
    }
    // The fault screen faults too: only the status LED is left (blinking, until the power is switched off)
    RCC->AHB4ENR |= RCC_AHB4ENR_GPIOCEN;
    __DSB();
    LED0_GPIO_Port->MODER = (LED0_GPIO_Port->MODER & ~GPIO_MODER_MODE1) | GPIO_MODER_MODE1_0;  // PC1 output
    while (true) {
        LED0_GPIO_Port->ODR ^= LED0_Pin;
        for (volatile uint32_t i = 0; i < 4000000; i++) {
        }
    }
}

extern "C" uint32_t boot_takeFault(uint32_t* duringInit) {
    // The record counts only after a software reset: after power-on the RAM is random (and is written before it is read).
    const uint32_t flags = RCC->RSR;
    RCC->RSR |= RCC_RSR_RMVF;
    uint32_t code = BOOT_FAULT_NONE;
    uint32_t count = 0;
    *duringInit = 0;
    if ((flags & RCC_RSR_SFTRSTF) && !(flags & (RCC_RSR_PORRSTF | RCC_RSR_BORRSTF))) {
        const uint32_t recCode = faultRecord->code;
        const uint32_t recInit = faultRecord->duringInit;
        const uint32_t recCount = faultRecord->count;
        if ((faultRecord->magic == kFaultMagic) && (faultRecord->check == ~(kFaultMagic ^ recCode ^ recInit ^ recCount))) {
            code = recCode;
            count = recCount;
            *duringInit = recInit;
        }
    }
    fault_write(BOOT_FAULT_NONE, 0, count);
    return code;
}

extern "C" void boot_clearFault(void) {
    fault_write(BOOT_FAULT_NONE, 0, 0);
}

int main() {
    // System Startup
    HAL_Init();

    // Fault of the pass before this one. During the clock / peripheral setup: only the screen is started (GPIO, on the
    // internal 64 MHz oscillator), the setup would fail again.
    uint32_t duringInit = 0;
    const uint32_t fault = boot_takeFault(&duringInit);
    if ((fault != BOOT_FAULT_NONE) && duringInit) {
        MX_GPIO_Init();
        controller.boot_showInitFault(fault);
    }

    // Configure Clocks
    SystemClock_Config();
    PeriphCommonClock_Config();

    // Initialize Hardware
    System_Initialize();
    Sdram_Initialize();

    // Initialize Boot Controller
    initRunning = 0;
    controller.initialize(fault);

    // Main Loop
    while (true) {
    }
}

extern "C" void SystemClock_Config(void) {
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

    /** Supply configuration update enable
     */
    HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY);

    /** Configure the main internal regulator output voltage
     */
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE0);

    while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {
    }

    /** Initializes the RCC Oscillators according to the specified parameters
     * in the RCC_OscInitTypeDef structure.
     */
    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    RCC_OscInitStruct.HSEState = RCC_HSE_ON;
    RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
    RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    RCC_OscInitStruct.PLL.PLLM = 1;
    RCC_OscInitStruct.PLL.PLLN = 68;
    RCC_OscInitStruct.PLL.PLLP = 1;
    RCC_OscInitStruct.PLL.PLLQ = 3;
    RCC_OscInitStruct.PLL.PLLR = 2;
    RCC_OscInitStruct.PLL.PLLRGE = RCC_PLL1VCIRANGE_3;
    RCC_OscInitStruct.PLL.PLLVCOSEL = RCC_PLL1VCOWIDE;
    RCC_OscInitStruct.PLL.PLLFRACN = 6144;
    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK) {
        Error_Handler();
    }

    /** Initializes the CPU, AHB and APB buses clocks
     */
    RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2 | RCC_CLOCKTYPE_D3PCLK1 | RCC_CLOCKTYPE_D1PCLK1;
    RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_ClkInitStruct.SYSCLKDivider = RCC_SYSCLK_DIV1;
    RCC_ClkInitStruct.AHBCLKDivider = RCC_HCLK_DIV2;
    RCC_ClkInitStruct.APB3CLKDivider = RCC_APB3_DIV2;
    RCC_ClkInitStruct.APB1CLKDivider = RCC_APB1_DIV2;
    RCC_ClkInitStruct.APB2CLKDivider = RCC_APB2_DIV2;
    RCC_ClkInitStruct.APB4CLKDivider = RCC_APB4_DIV2;

    if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_3) != HAL_OK) {
        Error_Handler();
    }

    /** Enables the Clock Security System
     */
    HAL_RCC_EnableCSS();
}

extern "C" void PeriphCommonClock_Config(void) {
    RCC_PeriphCLKInitTypeDef PeriphClkInitStruct = {0};

    /** Initializes the peripherals clock
     */
    PeriphClkInitStruct.PeriphClockSelection = RCC_PERIPHCLK_FMC | RCC_PERIPHCLK_SDMMC;
    PeriphClkInitStruct.PLL2.PLL2M = 1;
    PeriphClkInitStruct.PLL2.PLL2N = 30;
    PeriphClkInitStruct.PLL2.PLL2P = 1;
    PeriphClkInitStruct.PLL2.PLL2Q = 2;
    PeriphClkInitStruct.PLL2.PLL2R = 1;
    PeriphClkInitStruct.PLL2.PLL2RGE = RCC_PLL2VCIRANGE_3;
    PeriphClkInitStruct.PLL2.PLL2VCOSEL = RCC_PLL2VCOWIDE;
    PeriphClkInitStruct.PLL2.PLL2FRACN = 0;
    PeriphClkInitStruct.FmcClockSelection = RCC_FMCCLKSOURCE_PLL2;
    PeriphClkInitStruct.SdmmcClockSelection = RCC_SDMMCCLKSOURCE_PLL2;
    if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInitStruct) != HAL_OK) {
        Error_Handler();
    }
}

extern "C" void System_Initialize() {
    // Initialize HAL Modules
    MX_GPIO_Init();
    MX_DMA_Init();
    MX_BDMA_Init();
    MX_FMC_Init();
    MX_FATFS_Init();
    MX_I2C3_Init();
    MX_I2C4_Init();
    MX_I2S3_Init();
    // MX_SDMMC2_SD_Init();
    MX_TIM4_Init();
    MX_TIM5_Init();
    MX_TIM12_Init();
    MX_TIM13_Init();
    MX_TIM14_Init();
    MX_TIM15_Init();
    MX_TIM16_Init();
    MX_TIM17_Init();
    MX_TIM23_Init();
    MX_TIM24_Init();
}

extern "C" void Sdram_Initialize() {
    // Configure Sdram
    SDRAM_HandleTypeDef* hsdram = &hsdram1;
    // A local command struct (was an uninitialised pointer that wrote to 0x00000000, review 2026-12-04)
    FMC_SDRAM_CommandTypeDef command = {};
    FMC_SDRAM_CommandTypeDef* Command = &command;

    // 1. Clock Enable
    __IO uint32_t tmpmrd = 0;
    Command->CommandMode = FMC_SDRAM_CMD_CLK_ENABLE;
    Command->CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
    Command->AutoRefreshNumber = 1;
    Command->ModeRegisterDefinition = 0;
    HAL_SDRAM_SendCommand(hsdram, Command, SDRAM_TIMEOUT);
    HAL_Delay(1);

    // 2. Precharge All
    Command->CommandMode = FMC_SDRAM_CMD_PALL;
    Command->CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
    Command->AutoRefreshNumber = 1;
    Command->ModeRegisterDefinition = 0;
    HAL_SDRAM_SendCommand(hsdram, Command, SDRAM_TIMEOUT);

    // 3. Auto Refresh
    Command->CommandMode = FMC_SDRAM_CMD_AUTOREFRESH_MODE;
    Command->CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
    Command->AutoRefreshNumber = 4;
    Command->ModeRegisterDefinition = 0;
    HAL_SDRAM_SendCommand(hsdram, Command, SDRAM_TIMEOUT);

    // 4. Load Mode Register
    tmpmrd = (uint32_t)SDRAM_MODEREG_BURST_LENGTH_2 | SDRAM_MODEREG_BURST_TYPE_SEQUENTIAL | SDRAM_MODEREG_CAS_LATENCY_2 | SDRAM_MODEREG_OPERATING_MODE_STANDARD | SDRAM_MODEREG_WRITEBURST_MODE_SINGLE;
    Command->CommandMode = FMC_SDRAM_CMD_LOAD_MODE;
    Command->CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
    Command->AutoRefreshNumber = 1;
    Command->ModeRegisterDefinition = tmpmrd;
    HAL_SDRAM_SendCommand(hsdram, Command, SDRAM_TIMEOUT);

    // 5. Set Refresh Rate
    HAL_SDRAM_ProgramRefreshRate(hsdram, 1854);
}

void Error_Handler(void) {
    boot_fault(BOOT_FAULT_INIT);
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t* file, uint32_t line) {}
#endif
