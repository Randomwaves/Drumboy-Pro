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
#include "usart.h"

/* Extern Function Declarations ---------------------------------- */

extern "C" void SystemClock_Config();
extern "C" void PeriphCommonClock_Config();
extern "C" void Sdram_Initialize();
extern "C" void System_Initialize();

/* Caches -------------------------------------------------------- */

static void MPU_Config() {
    /// @brief MPU regions for the D-cache. RAM_D1 and SDRAM: normal memory, write-back, write-allocate (write-through
    /// is exposed to Cortex-M7 erratum 1259864, a load missing the last store); the SD driver cleans / invalidates its
    /// 32-byte aligned buffers around every DMA (sd_diskio.c). RAM_D2 / D3: non-cacheable (I2S, UART, I2C DMA buffers).
    /// Region 0 is the background: no access to the unused external ranges (0x60000000 - 0xDFFFFFFF: FMC NOR / NAND,
    /// OCTOSPI) that the default map leaves open to speculative reads. ITCM read-only after the startup copy (a stray
    /// write through a near-null pointer no longer patches audio code). Flash and DTCM keep the default map. The LCD is
    /// driven through GPIO registers, the FMC only serves the SDRAM. Called after Sdram_Initialize: normal memory may be
    /// read speculatively, an uninitialised FMC would stall.
    MPU_Region_InitTypeDef r = {0};
    HAL_MPU_Disable();

    // 0: background, 4 GB no access, sub-regions 0 / 1 / 2 / 7 (code and SRAM, peripherals, system) left to the default map
    r.Enable = MPU_REGION_ENABLE;
    r.Number = MPU_REGION_NUMBER0;
    r.BaseAddress = 0x00000000;
    r.Size = MPU_REGION_SIZE_4GB;
    r.SubRegionDisable = 0x87;
    r.AccessPermission = MPU_REGION_NO_ACCESS;
    r.TypeExtField = MPU_TEX_LEVEL0;
    r.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
    r.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;
    r.IsShareable = MPU_ACCESS_SHAREABLE;
    r.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
    HAL_MPU_ConfigRegion(&r);

    r.AccessPermission = MPU_REGION_FULL_ACCESS;
    r.TypeExtField = MPU_TEX_LEVEL1;
    r.IsCacheable = MPU_ACCESS_CACHEABLE;  // TEX 1, C 1, B 1: write-back, write-allocate
    r.IsBufferable = MPU_ACCESS_BUFFERABLE;
    r.IsShareable = MPU_ACCESS_NOT_SHAREABLE;

    // 1: SDRAM 16 MB (samples, delay / chorus lines, images)
    r.Number = MPU_REGION_NUMBER1;
    r.BaseAddress = 0xC0000000;
    r.Size = MPU_REGION_SIZE_16MB;
    r.SubRegionDisable = 0x00;
    r.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
    HAL_MPU_ConfigRegion(&r);

    // 2: RAM_D1 320 KB (a 512 KB region with the top three 64 KB subregions off): data, bss, heap, stack, .RamFunc
    r.Number = MPU_REGION_NUMBER2;
    r.BaseAddress = 0x24000000;
    r.Size = MPU_REGION_SIZE_512KB;
    r.SubRegionDisable = 0xE0;
    r.DisableExec = MPU_INSTRUCTION_ACCESS_ENABLE;
    HAL_MPU_ConfigRegion(&r);

    // 3 / 4: RAM_D2 32 KB, RAM_D3 16 KB: normal, non-cacheable (TEX 1, C 0, B 0), shareable
    r.TypeExtField = MPU_TEX_LEVEL1;
    r.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
    r.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;
    r.IsShareable = MPU_ACCESS_SHAREABLE;
    r.SubRegionDisable = 0x00;
    r.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
    r.Number = MPU_REGION_NUMBER3;
    r.BaseAddress = 0x30000000;
    r.Size = MPU_REGION_SIZE_32KB;
    HAL_MPU_ConfigRegion(&r);
    r.Number = MPU_REGION_NUMBER4;
    r.BaseAddress = 0x38000000;
    r.Size = MPU_REGION_SIZE_16KB;
    HAL_MPU_ConfigRegion(&r);

    // 5: ITCM 64 KB, read-only and executable (audio code, copied by the startup before this)
    r.Number = MPU_REGION_NUMBER5;
    r.BaseAddress = 0x00000000;
    r.Size = MPU_REGION_SIZE_64KB;
    r.AccessPermission = MPU_REGION_PRIV_RO;
    r.TypeExtField = MPU_TEX_LEVEL0;
    r.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
    r.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;
    r.IsShareable = MPU_ACCESS_NOT_SHAREABLE;
    r.DisableExec = MPU_INSTRUCTION_ACCESS_ENABLE;
    HAL_MPU_ConfigRegion(&r);

    HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);
}

/* DMA Buffers In D2 Ram (non-cacheable, MPU_Config) ------------- */
// .RAM_D2 is NOLOAD: zeroed at the start of main(), before any DMA starts

__attribute__((section(".RAM_D2"), aligned(32))) uint32_t i2s_rxBuffer[I2S_TOTAL_BUFFER_SIZE];
__attribute__((section(".RAM_D2"), aligned(32))) uint32_t i2s_txBuffer[I2S_TOTAL_BUFFER_SIZE];

/* Memory Allocation In D3 Ram ----------------------------------- */

// .RAM_D3 is NOLOAD too (an initialiser here would be dropped): zeroed in main()
__attribute__((section(".RAM_D3"))) uint8_t i2c3_rxData[2];
__attribute__((section(".RAM_D3"))) uint8_t i2c3_txData[2];
__attribute__((section(".RAM_D3"))) uint8_t i2c4_rxData[2];
__attribute__((section(".RAM_D3"))) uint8_t i2c4_txData[2];

/* Sync And Midi Buffers (UART DMA, D2 Ram) ------------------------ */

__attribute__((section(".RAM_D2"))) uint8_t midiRxData;

/* Global Controller Instance ------------------------------------ */

Controller controller;

int main() {
    // System Startup
    __disable_irq();
    // The bootloader jumps here with interrupts masked but NVIC lines still enabled / pending: start from a clean NVIC
    // (every peripheral used here enables its own line in its MSP init)
    for (uint8_t i = 0; i < 8; i++) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }
    __HAL_RCC_D2SRAM1_CLK_ENABLE();  // RAM_D2 (SRAM1 / SRAM2): DMA buffers
    __HAL_RCC_D2SRAM2_CLK_ENABLE();
    memset(i2s_rxBuffer, 0, sizeof(i2s_rxBuffer));  // .RAM_D2 / .RAM_D3 are not zeroed by the startup
    memset(i2s_txBuffer, 0, sizeof(i2s_txBuffer));
    midiRxData = 0;
    memset(i2c3_rxData, 0, sizeof(i2c3_rxData));
    memset(i2c3_txData, 0, sizeof(i2c3_txData));
    memset(i2c4_rxData, 0, sizeof(i2c4_rxData));
    memset(i2c4_txData, 0, sizeof(i2c4_txData));
    SCB->VTOR = APPLICATION_ADDRESS;
    SCB_InvalidateICache();
    SCB_InvalidateDCache();
    SCB_EnableICache();
    HAL_Init();

    // Enable FPU (Floating Point Unit)
    SCB->CPACR |= ((3UL << 10 * 2) | (3UL << 11 * 2));

    // Enable Hardware FTZ (Flush-to-Zero)
    __set_FPSCR(__get_FPSCR() | (1 << 24) | (1 << 25));
    // Interrupt handlers (the audio DMA interrupt) start with FPDSCR, not FPSCR: flush-to-zero and
    // default NaN there too, so denormals never slow down the DSP
    FPU->FPDSCR |= (1UL << 24) | (1UL << 25);
    __enable_irq();

    // Configure Clocks
    SystemClock_Config();
    PeriphCommonClock_Config();
    // SysTick at preempt 0 (sub 3): it can no longer be held off by TIM15 / EXTI / UART chains (HAL_GetTick and the
    // SYNC IN microsecond clock lost time behind them) and still never preempts the audio DMA (same preempt level, lower
    // sub priority); 2026-11-29 review
    HAL_NVIC_SetPriority(SysTick_IRQn, 0, 3);

    // Initialize Hardware
    System_Initialize();
    Sdram_Initialize();

    // D-cache: MPU regions first (DMA buffers non-cacheable, RAM_D1 / SDRAM write-back), then enable
    MPU_Config();
    SCB_EnableDCache();

    // Initialize Application
    controller.initialize();

    // Main Loop
    while (true) {
        controller.update();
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
    MX_USART1_UART_Init();
    MX_USART6_UART_Init();
    MX_TIM4_Init();
    MX_TIM5_Init();
    MX_TIM6_Init();
    MX_TIM7_Init();
    MX_TIM8_Init();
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
    FMC_SDRAM_CommandTypeDef Command;
    __IO uint32_t tmpmrd = 0;

    // 1. Clock Enable
    Command.CommandMode = FMC_SDRAM_CMD_CLK_ENABLE;
    Command.CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
    Command.AutoRefreshNumber = 1;
    Command.ModeRegisterDefinition = 0;
    HAL_SDRAM_SendCommand(hsdram, &Command, SDRAM_TIMEOUT);
    HAL_Delay(1);

    // 2. Precharge All
    Command.CommandMode = FMC_SDRAM_CMD_PALL;
    Command.CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
    Command.AutoRefreshNumber = 1;
    Command.ModeRegisterDefinition = 0;
    HAL_SDRAM_SendCommand(hsdram, &Command, SDRAM_TIMEOUT);

    // 3. Auto Refresh
    Command.CommandMode = FMC_SDRAM_CMD_AUTOREFRESH_MODE;
    Command.CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
    Command.AutoRefreshNumber = 4;
    Command.ModeRegisterDefinition = 0;
    HAL_SDRAM_SendCommand(hsdram, &Command, SDRAM_TIMEOUT);

    // 4. Load Mode Register
    tmpmrd = (uint32_t)SDRAM_MODEREG_BURST_LENGTH_2 | SDRAM_MODEREG_BURST_TYPE_SEQUENTIAL | SDRAM_MODEREG_CAS_LATENCY_2 | SDRAM_MODEREG_OPERATING_MODE_STANDARD | SDRAM_MODEREG_WRITEBURST_MODE_SINGLE;
    Command.CommandMode = FMC_SDRAM_CMD_LOAD_MODE;
    Command.CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
    Command.AutoRefreshNumber = 1;
    Command.ModeRegisterDefinition = tmpmrd;
    HAL_SDRAM_SendCommand(hsdram, &Command, SDRAM_TIMEOUT);

    // 5. Set Refresh Rate
    HAL_SDRAM_ProgramRefreshRate(hsdram, 1854);
}

/* Gpio Interrupts ----------------------------------------------- */

void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin) {
    if (controller.getMenu() != INIT_MENU) {
        switch (GPIO_Pin) {
            case MX_X_INT_Pin:
                controller.interruptLayerKeypadRead();
                break;
            case MX_A_INT_Pin:
                controller.interruptLeftKeypadRead();
                break;
            case MX_B_INT_Pin:
                controller.interruptRightKeypadRead();
                break;
            case ENCO_0A_Pin:
                controller.interruptEncoderRead(0);
                break;
            case ENCO_1A_Pin:
                controller.interruptEncoderRead(1);
                break;
            case ENCO_2A_Pin:
                controller.interruptEncoderRead(2);
                break;
            case ENCO_3A_Pin:
                controller.interruptEncoderRead(3);
                break;
            case ENCO_4A_Pin:
                controller.interruptEncoderRead(4);
                break;
            case ENCO_5A_Pin:
                controller.interruptEncoderRead(5);
                break;
            case ENCO_6A_Pin:
                controller.interruptEncoderRead(6);
                break;
            case ENCO_7A_Pin:
                controller.interruptEncoderRead(7);
                break;
            case BUTTON_Pin:
                controller.interruptFuncButtonRead();
                break;
            case SYNC_IN_PULSE_Pin:
                controller.interruptSyncInPulse();
                break;
        }
    }
}

/* Timer Interrupts ---------------------------------------------- */

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef* htim) {
    if (htim->Instance == TIM4) controller.interruptMidiTxClock();
    if (htim->Instance == TIM5) controller.interruptTransition();
    if (htim->Instance == TIM6) controller.interruptSystemPreset();
    if (htim->Instance == TIM7) controller.interruptEncoderPreset();
    if (htim->Instance == TIM8) controller.interruptLedEq();
    if (htim->Instance == TIM12) controller.interruptUpKeyRead();
    if (htim->Instance == TIM13) controller.interruptDownKeyRead();
    if (htim->Instance == TIM14) controller.interruptLongKeyRead();
    if (htim->Instance == TIM15) controller.interruptPlay();
    if (htim->Instance == TIM16) controller.interruptText();
    if (htim->Instance == TIM17) controller.interruptSd();
    if (htim->Instance == TIM23) controller.interruptBeatSync();
    if (htim->Instance == TIM24) controller.interruptLimitAlert();
}

void HAL_TIM_ErrorCallback(TIM_HandleTypeDef* htim) {}

/* I2s Interrupts ------------------------------------------------ */

// 1. Half Transfer (Process First 32 Samples)
void HAL_I2SEx_TxRxHalfCpltCallback(I2S_HandleTypeDef* hi2s) {
    if (hi2s->Instance == SPI3) {
        controller.processAudioBlock(&i2s_rxBuffer[0], &i2s_txBuffer[0]);
    }
}

// 2. Complete Transfer (Process Second 32 Samples)
void HAL_I2SEx_TxRxCpltCallback(I2S_HandleTypeDef* hi2s) {
    if (hi2s->Instance == SPI3) {
        controller.processAudioBlock(&i2s_rxBuffer[I2S_BLOCK_SIZE * 2], &i2s_txBuffer[I2S_BLOCK_SIZE * 2]);
    }
}

// The H7 HAL calls HAL_I2S_ErrorCallback on a DMA error (it has no TxRx error hook; the one that was here was never
// called). The DMA is already stopped: the main loop restarts it (2026-11-27).
void HAL_I2S_ErrorCallback(I2S_HandleTypeDef* hi2s) {
    if (hi2s->Instance == SPI3) {
        controller.i2sRequestRestart();
    }
}

/* I2c Interrupts ------------------------------------------------ */

void HAL_I2C_MemTxCpltCallback(I2C_HandleTypeDef* hi2c) {
    if (hi2c->Instance == I2C3) {
    }
    if (hi2c->Instance == I2C4) {
    }
}

void HAL_I2C_MemRxCpltCallback(I2C_HandleTypeDef* hi2c) {
    if (hi2c->Instance == I2C3) {
    }
    if (hi2c->Instance == I2C4) {
    }
}

void HAL_I2C_ErrorCallback(I2C_HandleTypeDef* hi2c) {
    // Keypad reads are the only interrupt/DMA transfers on I2C3 (the DAC uses blocking calls)
    if (hi2c->Instance == I2C3) controller.interruptKeypadI2cError();
}

/* Uart Interrupts ----------------------------------------------- */

void HAL_UART_TxCpltCallback(UART_HandleTypeDef* huart) {
    if (huart == &huart6) {
        controller.serviceMidiTx();
    }
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef* huart) {
    if (huart == &huart1) {
        controller.receiveMidiCommand();
        HAL_UART_Receive_DMA(&huart1, &midiRxData, 1);
    }
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef* huart) {
    if (huart == &huart1) {
        HAL_UART_Receive_DMA(&huart1, &midiRxData, 1);
    }
    // A failed MIDI OUT transfer never reports "complete": release the queue here, or MIDI out
    // would stay blocked until power-off.
    if (huart == &huart6) {
        controller.serviceMidiTx();
    }
}

extern "C" void faultReset(void);

void Error_Handler(void) {
    faultReset();  // stop the audio DMA and restart (stm32h7xx_it.c)
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t* file, uint32_t line) {}
#endif
