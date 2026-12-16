#ifndef __CONTROLLER_H
#define __CONTROLLER_H

#include <cctype>

#include "Dac.h"
#include "Global.h"
#include "lcd/Lcd.h"
#include "panel/Panel.h"
#include "ui/TabStrip.h"
#include "MenuPages.h"
#include "MelodicPerformance.h"
#include "fatfs.h"
#include "main.h"
#include "sdmmc.h"
#include "stm32h7xx_hal.h"
#include "string.h"

// clang-format off

/* Memory Allocation In D1 Ram ----------------------------------- */

extern uint32_t i2s_rxBuffer[I2S_TOTAL_BUFFER_SIZE];
extern uint32_t i2s_txBuffer[I2S_TOTAL_BUFFER_SIZE];

/* Memory Allocation In D3 Ram ----------------------------------- */

extern __attribute__((section(".RAM_D3"))) uint8_t i2c3_rxData[2];
extern __attribute__((section(".RAM_D3"))) uint8_t i2c3_txData[2];
extern __attribute__((section(".RAM_D3"))) uint8_t i2c4_rxData[2];
extern __attribute__((section(".RAM_D3"))) uint8_t i2c4_txData[2];

/* Sync And Midi Buffers ----------------------------------------- */

extern "C" uint8_t midiRxData;

/* Peripheral Handles -------------------------------------------- */

extern "C" UART_HandleTypeDef huart1;                                   // Midi-rx
extern "C" UART_HandleTypeDef huart6;                                   // Midi-tx

/* Timer Handles ------------------------------------------------- */

extern "C" TIM_HandleTypeDef htim4;                                     // Midi clock timer
extern "C" TIM_HandleTypeDef htim5;                                     // Transition timer
extern "C" TIM_HandleTypeDef htim6;                                     // System preset timer
extern "C" TIM_HandleTypeDef htim7;                                     // Encoder preset timer
extern "C" TIM_HandleTypeDef htim8;                                     // Eq timer
extern "C" TIM_HandleTypeDef htim12;                                    // Up long press timer
extern "C" TIM_HandleTypeDef htim13;                                    // Down long press timer
extern "C" TIM_HandleTypeDef htim14;                                    // Key long press timer
extern "C" TIM_HandleTypeDef htim15;                                    // Play timer
extern "C" TIM_HandleTypeDef htim16;                                    // Text timer
extern "C" TIM_HandleTypeDef htim17;                                    // Sd check timer
extern "C" TIM_HandleTypeDef htim23;                                    // Beat sync timer
extern "C" TIM_HandleTypeDef htim24;                                    // Limit alert timer

class Controller {
    // menu adapters on common/ui (MenuPages.h) read the module state
    friend class FilterMenu;
    friend class MixerMenu;
    friend class RhythmMenu;
    friend class MetroMenu;
    friend class IoMenu;
    friend class ReverbMenu;
    friend class EqMenu;
    friend class EffectMenu;
    friend class LfoMenu;
    friend class InstMenu;
    friend class SongMenu;
    friend class GlobalMenu;
    friend class FileMenu;

   private:
    /* Core System Modules --------------------------------------- */

    Io io;                                                              // Hardware I/O abstraction (Sync, MIDI etc.)
    Mixer mixer;                                                        // Master mixer for volume and routing
    Rhythm rhythm;                                                      // Rhythm configuration (BPM, Time Signature)
    Metronome metronome;                                                // Metronome timing and sound generator
    Lpf lpf[kLpfLibrarySize];                                           // Master Low-Pass Filters for anti-aliasing/tone
    Eq eq;                                                              // Global Equalizer
    Filter filter[kFilterLibrarySize];                                  // Multimode filters for instrument layers
    Effect effect[kEffectLibrarySize];                                  // Multi-effects (Delay, Chorus, etc.)
    Reverb reverb;                                                      // Global Reverb engine

    /* Preset Data Buffers --------------------------------------- */

    char dataSystemPreset[kSystemPresetDataSize];                       // Buffer for global system settings
    char dataEncoderGlobalPreset[kEncoderGlobalPresetDataSize];         // Shared encoder mappings
    char dataEncoderLocalPreset[kEncoderLocalPresetDataSize];           // Context-specific encoder values

    /* Libraries & Data Structures ------------------------------- */

    Lfo lfoLibrary[kLfoLibrarySize];                                    // Collection of all LFO configurations
    Layer layerLibrary[kLayerLibrarySize];                              // Collection of all instrument layers (Drum kits/Synths)

    /* Clipboard / Buffered Operations --------------------------- */

    LfoCopy lfoCopy;                                                    // Temporary storage for LFO copy/paste
    LayerInstCopy layerInstCopy;                                        // Temporary storage for Instrument settings
    LayerSongCopy layerSongCopy;                                        // Temporary storage for Sequencer patterns

    /* Real-Time Playback Data ----------------------------------- */

    MetroPlayData metroPlayData;                                        // Current state of metronome playback
    LfoPlayData lfoPlayData[10];                                        // Real-time phase/value for active LFOs
    LayerPlayData layerPlayData[10];                                    // Sample playback state for instrument layers

    SampleSector sampleSectorLibrary[kSampleSectorLibrarySize];         // SD Card sample indexing
    uint32_t sampleSectorFreeSeq = 0;                                   // release counter for SampleSector::freedSeq
    bool sampleSectorInUse(uint8_t sectorNum_) const;                   // a playing beat still reads this sector
    uint8_t sdReadFailCount = 0;                                        // Consecutive sample-load read failures; triggers SD remount at 3

    volatile uint32_t i2sOvrCount = 0;                                  // I2S3 rx overruns; nonzero means word alignment may have shifted
    volatile uint32_t i2sUdrCount = 0;
    volatile bool i2sRestart = false;                                   // an I2S DMA error / rx overrun: update() restarts the stream
    volatile uint32_t i2sRestartCount = 0;                                  // I2S3 tx underruns (circular DMA replays stale data when the isr is late: this does not count a missed block)

    // Audio load measurement: the audio isr times every block with DWT and keeps the longest
    // one; every 0.5 s the main loop reads and clears it (CPU box = peak of that half second).
    volatile uint32_t audioLoadMaxCycles = 0;

    /* Audio (ControllerAudio.cpp; buffers and DSP state in DTCM) - */

    float audioPeak_L;                                                  // Peak meter value for Left channel
    float audioPeak_R;                                                  // Peak meter value for Right channel

    // SYNTH note requests, one per layer: written by synth_trigger() (timer / main loop) in a critical
    // section, taken by the audio interrupt at the next block
    SynthNote synthNote[kLayerLibrarySize];
    volatile bool synthNotePending[kLayerLibrarySize] = {};

    /* Navigation & Selection State ------------------------------ */

    int8_t selectedLayerNum;                                            // Currently focused instrument layer
    int16_t selectedBeatNum;                                            // Currently focused sequencer step (int16: 128 beats)
    int8_t selectedLfoNum;                                              // Currently focused LFO
    uint8_t activeEncoderBank;                                          // Current mapping for rotary encoders
    uint8_t activeSongBank;                                             // Currently playing pattern bank
    uint8_t targetSongBank;                                             // Bank queued for next transition
    melodic::Config melodicPerformance;                                // Runtime-only Note mode; project format is unchanged
    melodic::MidiHitQueue melodicMidiHits;
    melodic::Progression progression;
    uint8_t progressionArpRate = 1;  // Stock three-note rate.
    uint8_t progressionGate = kSynthDefaultGate;
    bool progressionOpen = false;
    melodic::FollowRoute harmonyRoutes[kLayerLibrarySize] = {};
    volatile uint32_t melodicBankEpoch = 0;
    volatile uint32_t melodicSequenceTick = 0;
    struct MonitoredBeat {
        uint32_t due = 0;
        uint16_t position = 0;
        uint8_t bank = 0;
        bool active = false;
    };
    MonitoredBeat monitoredBeats[kLayerLibrarySize][4] = {};
    uint32_t simpleBeatNextTick[kLayerLibrarySize] = {};
    uint16_t simpleBeatPosition[kLayerLibrarySize] = {};
    volatile bool harmonySeedPending = false;
    volatile uint16_t harmonyStep[kLayerLibrarySize] = {};              // One sequenced root/chord snapshot per layer

    bool bankShiftFlag;                                                 // Indicates bank switch is pending
    bool bankActionFlag;                                                // Trigger for bank transition logic

    /* Menu & UI State ------------------------------------------- */

    Menu menu;                                                          // Current active menu
    Menu preMenu;                                                       // Previous menu for "Back" functionality
    int8_t menuTab;                                                     // Current horizontal tab index
    int8_t preMenuTab;                                                  // Previous tab index

    /* Pattern Recording Presets --------------------------------- */

    int8_t preBeatFillType;                                             
    int8_t preBeatFillPattern;
    int8_t preBeatFillTime;
    int8_t preBeatFillLevel;
    int16_t preBeatLevel;                                                // LEVEL of the drawn fill graph

    /* Sd Card & Filesystem -------------------------------------- */

    bool sdInsertCheck;                                                 // Hardware detection of SD card presence
    bool loadAction;                                                    // Flag to trigger file loading
    bool saveAction;                                                    // Flag to trigger file saving
    uint16_t fileLibrarySize;                                           // Total projects found on SD
    uint16_t drumkitLibrarySize;                                        // Total drum kits found on SD
    uint16_t instLibrarySize;                                           // Total instruments found on SD
    uint16_t sampleLibrarySize[kInstLibraryMaxSize];                    // Sample count per instrument folder
    uint32_t totalSampleLibrarySize;

    /* Sequencer Timing & Intervals ------------------------------ */

    uint16_t songInterval;                                              // Total samples in the full loop
    uint16_t barInterval;                                               // Total samples in one bar
    uint16_t measureInterval;                                           // Total samples in one measure (beat)
    uint16_t playInterval;                                              // Current sample position in the loop
    uint16_t stopInterval;                                              // Target position for planned stop
    uint16_t resetInterval;                                             // Target position for planned reset

    bool stopFlag;                                                      // Request to stop transport on next boundary
    bool resetFlag;                                                     // Request to reset transport on next boundary

    /* Alerts & Overlays ----------------------------------------- */

    bool alertFlag;                                                     // True if a confirmation dialog is active
    AlertType alertType;                                                // Type of alert (Save?, Overwrite?, etc.)

    /* UI Icons -------------------------------------------------- */

    Icon resetIcon;
    Icon playIcon;
    Icon stopIcon;
    Icon recordIcon;
    bool resetPlayFlag;
    volatile bool playRestartPending = false;                          // loop wrap seen by interruptPlay(); the main loop restarts the play line

    FileStatus fileStatus;                                             // Current operation status of project files
    FileStatus drumkitStatus;                                           // Current operation status of drum kits

    TriggerMode triggerMode;                                            // Quantization setting
    bool playActive;                                                    // Transport status: Playing
    bool recordActive;                                                  // Transport status: Recording
    bool precountPendingBeat[kLayerLibrarySize];                        // Layer hits during precount, committed to interval 0 when playback starts
    volatile bool precountCommitPending = false;                        // set by interruptPlay at the end of the precount: main loop commits the hits
    uint16_t precountCommitInterval = 0;                                // ... at this position (where playback resumed)
    volatile uint8_t transportDrawPending = 0;                          // stop() / reset() from interruptPlay: bit 0 clear countdown, bit 1 bank tab
    bool playArmed;                                                     // Slave mode: waiting for master START to play
    bool recordArmed;                                                   // Slave mode: waiting for master START to record
    bool ignoreNextMidiStopAfterSpecialCmd;

    uint32_t playTimerPeriod;                                           // Last integer ARR written to TIM15 (whole microseconds)
    uint32_t measureTimerPeriod;                                        // Calculated period for hardware Measure Pulse

    uint32_t midiClockPeriod;                                           // Last integer ARR written to TIM4 (whole microseconds)

    // TIM15/TIM4 ARR values are whole microseconds, but 60e6/(tempoFine*kMeasureInterval)
    // is essentially never an integer, so a single rounded reload leaves the same
    // sub-microsecond remainder every tick — a fixed-direction bias that accumulates
    // linearly (tens of ms over a few minutes) instead of averaging out. These carry
    // that remainder forward each ISR firing (DDA/Bresenham-style) so the ARR dithers
    // between floor and ceil and the long-run average period matches the real BPM
    // exactly, eliminating the drift instead of merely shrinking it. See
    // updatePlayTimerPeriod(), interruptPlay(), interruptMidiTxClock().
    float playTimerPeriodExact = 0.0f;
    float playTimerPeriodAccum = 0.0f;
    float midiClockPeriodExact = 0.0f;
    float midiClockPeriodAccum = 0.0f;

    /* UI Visuals ------------------------------------------------ */

    uint16_t playX;                                                     // Horizontal pixel position of the playhead
    float playXRatio;                                                   // Normalized 0.0-1.0 position of the playhead
    RGB16Color playColor;                                               // Color of the UI playhead

    /* Center Panel / Status Box / Tab Value Bar ----------------- */

    PanelType panelType = PANEL_NONE;                                   // Panel currently shown over the grid (PANEL_NONE = grid visible)
    int8_t panelIndex = -1;                                             // Instance of that panel (filter / effect / lfo / layer number)

    bool statusBoxReady = false;                                        // Set once the page is drawn; enables 1 s status updates
    uint32_t statusBoxLastTick = 0;
    int16_t statusCpuWidth = -1;                                        // Last drawn bar widths (-1 = not drawn)
    int16_t statusMemWidth = -1;
    RGB16Color statusCpuColor = CYAN;

    // Tab value bars: ui::TabStrip tabStrip (state, diff drawing, sweep after a menu change)

    /* Action Flags (Handled In Update Loop) --------------------- */   // Logic: 'KeyFlag' detects button hold; 'ActionFlag' executes the logic

    bool lfoCopyKeyFlag, lfoCopyActionFlag;
    bool lfoPasteKeyFlag, lfoPasteActionFlag;
    bool lfoResetKeyFlag, lfoResetActionFlag;
    bool layerInstCopyKeyFlag, layerInstCopyActionFlag;
    bool layerInstPasteKeyFlag, layerInstPasteActionFlag;
    bool layerInstResetKeyFlag, layerInstResetActionFlag;
    bool layerSongCopyKeyFlag, layerSongCopyActionFlag;
    bool layerSongPasteKeyFlag, layerSongPasteActionFlag;
    bool layerSongResetKeyFlag, layerSongResetActionFlag;
    int8_t layerSongResetLayer = -1;                                    // long CLEAR: the layer / bank it was held on (latched by the timer)
    uint8_t layerSongResetBank = 0;

    volatile bool precountClockRestart = false;                         // precount running: MIDI Start, sync-out divider and clock phase restart at the first play tick
    uint16_t layerPrevDataPos[kLayerLibrarySize] = {};                  // interruptPlay: last position of a looped layer (jump -> pointer)
    volatile uint16_t recordSkipWrap = 0;                               // one bit per layer: beat recorded just before the loop end, skipped once at the loop start
    volatile bool testAdvancePending = false;                           // function button pressed in the factory test; test() steps the mode
    volatile bool keypadReadError = false;                              // set by the I2C3 error callback; keyboard_read() drops that read
    volatile bool sdRemovedAlertFlag = false;                           // SD removed in TIM17 isr; alert drawn in main loop
    bool layerFillCopyKeyFlag;
    bool layerFillPasteKeyFlag;

    bool rhythmUnlockKeyFlag, rhythmUnlockActionFlag;
    bool rhythmLockKeyFlag, rhythmLockActionFlag;

    /* Mixer & Amplifier Flags ----------------------------------- */

    bool masterUnmuteKeyFlag, masterUnmuteActionFlag;
    bool masterMuteKeyFlag, masterMuteActionFlag;
    bool hpMuteKeyFlag, hpMuteActionFlag;
    bool hpUnmuteKeyFlag, hpUnmuteActionFlag;
    bool loMuteKeyFlag, loMuteActionFlag;
    bool loUnmuteKeyFlag, loUnmuteActionFlag;
    bool liMuteKeyFlag, liMuteActionFlag;
    bool liUnmuteKeyFlag, liUnmuteActionFlag;

    /* Ui & Notification Flags ----------------------------------- */

    bool textCopyFlag, textPasteFlag, textClearFlag, textArmedFlag;
    bool limitAlertShowFlag, limitAlertClearFlag, limitAlertActive;
    bool limitLayerFlag[kLayerLibrarySize];

    bool systemPresetSaveFlag, systemPresetSaveActive;
    bool encoderPresetSaveFlag, encoderPresetSaveActive;

    FillCopyData fillCopy;              

    int8_t fileMenuCounter;
    int8_t drumkitMenuCounter;
    int8_t activeFileNum;              // File slot currently loaded into RAM (-1 = none/unsaved); kept in sync by load/save/clear so clearing this slot can also blank the live project.
    int8_t activeDrumkitNum;           // Drumkit slot currently loaded into RAM (-1 = none/unsaved); same purpose as activeFileNum but for the Drumkit menu.
    uint8_t fileSlotState[kFileLibrarySize] = {};       // FileStatus of every FILE slot (library scan, each slot check): the slot map
    uint8_t drumkitSlotState[kDrumkitLibrarySize] = {}; // the same for DRUMKIT
    uint8_t slotMapDrawn[kSlotMapSize] = {};            // what each slot-map cell shows (state | 0x80 selected), 0xFF = draw it

    /* Transition & Animation Flags ------------------------------ */

    uint8_t transitionShowFlag;
    bool transitionClearFlag;
    bool transitionShowMenu, transitionClearMenu;
    bool transitionShowEncoder[kEncoderSize], transitionClearEncoder[kEncoderSize];


    /* Input Engine Status --------------------------------------- */

    bool keyboardActive;                                                // Gate for processing button presses
    bool encoderActive;                                                 // Gate for processing rotary rotations
    bool encoderFastMode;                                               // High-speed increment modifier
    bool encoderSlowMode;                                               // Fine-tuning increment modifier
    bool upDownKeyLongActive;                                           // Enables long-press repeat behavior

    /* Led Output State ------------------------------------------ */

    bool ledEqPlayMode;                                                 // LED bars act as visualizer
    bool ledLayerPlayMode;                                              // LED pads act as beat indicators
    bool ledEqReadFlag[2], ledEqDrawFlag[2];                            // Peak data exchange flags
    float ledEqReadData[2];                                             // Raw peak values from DSP
    uint16_t ledEqDrawData[2];                                          // Calculated bitmask for I2C LED expanders
    bool ledLayerSelectFlag;                                            // Highlight selected layer on pads
    uint16_t ledLayerSelectData;
    bool ledLayerPlayFlag;                                              // Flash current layer trigger
    uint16_t ledLayerPlayData;

    float ledEqCurrentLevel[2];                                         // Internal smoothing for LED meters
    uint16_t ledEqLastSentData[2];                                      // Previous I2C value (to avoid redundant writes)
    uint8_t ledEqPriorityChannel;                                       // Used for multi-meter balancing

    /* Miscellaneous --------------------------------------------- */

    bool animation;                                                     // Toggle for UI animations
    bool textShow;                                                      // Toggle for descriptive text overlays
    bool sampleFadeOut;                                                 // Triggers volume ramp down on stop
    uint16_t counterA = 0;                                              // General purpose debug counters
    uint16_t counterB = 0;

   public:
    void i2sRequestRestart() { i2sRestart = true; }  // HAL_I2S_ErrorCallback (main.cpp): update() restarts the I2S DMA
    /* Lifecycle ------------------------------------------------- */

    Controller();                                                       // Constructor: Initializes internal variables to zero/default
    ~Controller();                                                      // Destructor: Handles cleanup of dynamic memory or peripherals

    /* Hardware Peripherals -------------------------------------- */

    Lcd lcd;                                                            // Main graphical display controller
    Dac dac;                                                            // High-fidelity audio output interface
    Sd  sd;                                                             // SD card filesystem manager

    ui::TabStrip tabStrip{lcd};                                         // Menu tabs: value bars for every menu, pages of the menus on common/ui
    FilterMenu filterMenu[2] = {{*this, 0}, {*this, 1}};                // Menus on common/ui (MenuPages.h, end of Controller.cpp)
    MixerMenu mixerMenu{*this};
    RhythmMenu rhythmMenu{*this};
    MetroMenu metroMenu{*this};
    IoMenu ioMenu{*this};
    ReverbMenu reverbMenu{*this};
    EqMenu eqMenu{*this};
    EffectMenu effectMenu[2] = {{*this, 0}, {*this, 1}};
    LfoMenu lfoMenu{*this};
    InstMenu instMenu{*this};
    SongMenu songMenu{*this};
    GlobalMenu globalMenu{*this};
    FileMenu fileMenu{*this, false};
    FileMenu drumkitMenu{*this, true};
    const ui::Page* menuPage(uint8_t menu_);                            // page of a menu on common/ui (nullptr: drawn the old way)
    void lcd_refreshMenuTabs();                                         // main loop: redraw changed tabs of the current menu
    bool encoder_lfoActive(EncoderFunc function_);                     // GLOBAL ACTIVE LFO 1-10: toggles that LFO; false: other function
    bool encoder_stepTable(EncoderFunc function_, int8_t dir_);         // encoder step through the menu table (MenuPages.h); false: not handled

    /* Input Hardware -------------------------------------------- */

    Keyboard keyboard;                                                  // Button matrix handler (Layers, Left, Right keypads)

    Encoder encoder[kEncoderSize];                                      // Physical rotary encoder instances
    EncoderFunc encoderGlobalFunction[kEncoderBankSize][kEncoderSize] = {};

    uint16_t encCounter;                                                // Global counter for tracking aggregate encoder activity

    /* Visual Output Hardware ------------------------------------ */

    Led ledEqLeft;                                                      // Left-channel LED VU/EQ meter
    Led ledEqRight;                                                     // Right-channel LED VU/EQ meter
    Led ledLayer;                                                       // Multi-color performance pad indicators

    /* State Accessors (Getters) --------------------------------- */

    Io     getIo()    { return io; }                                    // Get MIDI/Sync state
    Mixer  getMixer() { return mixer; }                                 // Get Master audio levels
    Menu   getMenu()  { return menu; }                                  // Get currently active UI screen

    TestMode testMode;                                                  // Current hardware diagnostic sub-mode

    /* Main Functions -------------------------------------------- */

    void initialize();
    void update();
    void test();
    void test_advance();

    /* Preset Functions ------------------------------------------ */

    void loadSystemPreset();
    void saveSystemPreset();

    void loadEncoderPreset();
    void saveEncoderPreset();

    /* Sync Functions -------------------------------------------- */

    bool enqueueMidiTx(const uint8_t* data, uint8_t len);
    void serviceMidiTx();
    void receiveMidiCommand();

    /* Song Functions -------------------------------------------- */

    void calculateSongInterval();
    uint16_t calculateTriggerInterval();
    void adjustMeasureBarTiming();
    void updatePlayTimerPeriod();

    /* Keyboard Functions ---------------------------------------- */

    void keyboard_initialize();
    void keyboard_read();
    void keyboard_action();
    void keyboard_test();

    void keyboard_enable();
    void keyboard_disable();

    void keyboard_upLong();
    void keyboard_downLong();

    void keyboard_resetI2C();
    void keyboard_cancelLongPress();

    /* Encoder Functions ----------------------------------------- */

    void encoder_initialize();
    void encoder_read();
    void encoder_action();
    void encoder_update();
    void encoder_test();

    void encoder_enable();
    void encoder_disable();

    void encoder_selectBank(uint8_t bankNum_);
    void encoder_setGlobalFunction(uint8_t bankNum_, uint8_t encoderNum_, EncoderFunc function_);

    void encoder_incValue(uint8_t encoderNum_);
    void encoder_decValue(uint8_t encoderNum_);

    /* Led Functions --------------------------------------------- */

    void led_initialize(bool animate_);
    void led_action();

    /* Timer Functions ------------------------------------------- */

    void startMidiClockTimer() { HAL_TIM_Base_Start_IT(&htim4); }
    void stopMidiClockTimer() { HAL_TIM_Base_Stop_IT(&htim4); }
    void startTransitionTimer() { HAL_TIM_Base_Start_IT(&htim5); }
    void stopTransitionTimer() {
        HAL_TIM_Base_Stop_IT(&htim5);
        __HAL_TIM_SET_COUNTER(&htim5, 0);
    }
    void startSystemPresetTimer() { HAL_TIM_Base_Start_IT(&htim6); }
    void stopSystemPresetTimer() {
        HAL_TIM_Base_Stop_IT(&htim6);
        __HAL_TIM_SET_COUNTER(&htim6, 0);
    }
    void startEncoderPresetTimer() { HAL_TIM_Base_Start_IT(&htim7); }
    void stopEncoderPresetTimer() {
        HAL_TIM_Base_Stop_IT(&htim7);
        __HAL_TIM_SET_COUNTER(&htim7, 0);
    }
    void startEqTimer() { HAL_TIM_Base_Start_IT(&htim8); }
    void stopEqTimer() {
        HAL_TIM_Base_Stop_IT(&htim8);
        __HAL_TIM_SET_COUNTER(&htim8, 0);
    }
    void startUpKeyTimer() { HAL_TIM_Base_Start_IT(&htim12); }
    void stopUpKeyTimer() {
        HAL_TIM_Base_Stop_IT(&htim12);
        __HAL_TIM_SET_COUNTER(&htim12, 0);
    }
    void startDownKeyTimer() { HAL_TIM_Base_Start_IT(&htim13); }
    void stopDownKeyTimer() {
        HAL_TIM_Base_Stop_IT(&htim13);
        __HAL_TIM_SET_COUNTER(&htim13, 0);
    }
    // The long-press count always starts from 0: a press released early (e.g. an aborted MIXER
    // mute) must not shorten the next long press of another function.
    void startLongKeyTimer() {
        keyboard.longKeyCounter = 0;
        HAL_TIM_Base_Start_IT(&htim14);
    }
    void stopLongKeyTimer() {
        HAL_TIM_Base_Stop_IT(&htim14);
        __HAL_TIM_SET_COUNTER(&htim14, 0);
        keyboard.longKeyCounter = 0;
    }
    void startPlayTimer() { HAL_TIM_Base_Start_IT(&htim15); }
    void stopPlayTimer() { HAL_TIM_Base_Stop_IT(&htim15); }
    void startTextTimer() { HAL_TIM_Base_Start_IT(&htim16); }
    void stopTextTimer() {
        HAL_TIM_Base_Stop_IT(&htim16);
        __HAL_TIM_SET_COUNTER(&htim16, 0);
    }
    void startSdTimer() { HAL_TIM_Base_Start_IT(&htim17); }
    void stopSdTimer() {
        HAL_TIM_Base_Stop_IT(&htim17);
        __HAL_TIM_SET_COUNTER(&htim17, 0);
    }
    void startBeatSyncTimer() { HAL_TIM_Base_Start_IT(&htim23); }
    void stopBeatSyncTimer() {
        HAL_TIM_Base_Stop_IT(&htim23);
        __HAL_TIM_SET_COUNTER(&htim23, 0);
    }
    void startLimitAlertTimer() { HAL_TIM_Base_Start_IT(&htim24); }
    void stopLimitAlertTimer() {
        HAL_TIM_Base_Stop_IT(&htim24);
        __HAL_TIM_SET_COUNTER(&htim24, 0);
    }

    /* Dac Functions --------------------------------------------- */

    void dac_initialize();

    /* Sd Functions ---------------------------------------------- */

    SdResult sd_initialize();
    SdResult sd_reinitialize();
    SdResult sd_detect();
    SdResult sd_mount();
    SdResult sd_unmount();
    SdResult sd_getLabel();
    SdResult sd_setLabel();
    SdResult sd_getSpace();
    SdResult sd_checkFileExist(const char* fileAddress);
    SdResult sd_checkFolderExist(const char* folderAddress);
    uint8_t file_version(const uint8_t* main_);
    void file_markVersion(uint8_t* main_);
    uint16_t file_convertMainV1(uint8_t* d_);
    void file_buildExtMain(uint8_t* ext_, bool defaults_);
    bool file_writeExt(bool project_);
    void file_buildExtLfo(uint8_t* lfo_, bool defaults_);                       // LFO block
    void file_applyExtLfo(const uint8_t* lfo_);
    void file_applyExtMain(const uint8_t* ext_, bool project_, uint8_t version_);   // version_: SAMPLE / SYNTH byte from format 2
    bool file_loadExt(const char* fileName_, uint32_t offset_, uint8_t version_, bool project_);  // false: format-2+ block unreadable
    bool file_writeDefaultExt(bool project_, uint8_t version_, const uint8_t* main_ = nullptr);  // main_: converter (format-1 main block)
    bool file_writeEmptySongs();                                        // empty song blocks, format kFileFormatVersion
    bool file_copy(const char* from_, const char* to_);
    bool file_openSave();
    bool file_commitSave(const char* slotName_, bool written_);
    int8_t file_convertOne(const char* name_, const char* backup_, const char* ref_, bool project_);
    void sd_convertOldFiles(bool showProgress_);
    const char* global_signOf(uint8_t function_);
    bool layerSongCopySynth = false;                                    // song copy came from a synth layer
    bool soloActive = false;                                            // any layer SOLO (STYLE key)
    bool layerAudible(uint8_t layerNum_) const { return !layerLibrary[layerNum_].mute && (!soloActive || layerLibrary[layerNum_].style); }
    SdResult sd_loadImage(const char* fileAddress, uint32_t paletteAddress, uint32_t dataAddress, uint16_t paletteSize, uint16_t width, uint16_t height, RGBMode mode);
    void sd_clearLayerImageNames();  // the layer images' name placeholder to black (boot fade)
    void sd_getLibraries();
    SdResult sd_getFileLibrary();
    SdResult sd_getDrumkitLibrary();
    void sd_getInstLibrary();
    void sd_getSampleLibrary();
    SdResult sd_checkFile(uint8_t fileNum_);
    SdResult sd_loadFile(uint8_t fileNum_);
    SdResult sd_saveFile(uint8_t fileNum_);
    SdResult sd_clearFile(uint8_t fileNum_);
    SdResult sd_checkDrumkit(uint8_t kitNum_);
    SdResult sd_loadDrumkit(uint8_t kitNum_);
    SdResult sd_saveDrumkit(uint8_t kitNum_);
    SdResult sd_clearDrumkit(uint8_t kitNum_);
    SdResult sd_checkSamplesInUse();
    FRESULT sd_createDirectory(const char* path);
    FRESULT sd_deleteDirectory(const char* path);
    void sd_debug(const char* msg, FRESULT res);

    static inline int compareWords(const void* str1, const void* str2) { return strcmp(*(char**)str1, *(char**)str2); }
    static inline void sortWords(char* words[], int count) { qsort(words, count, sizeof(words[0]), compareWords); }

    /* Sdram Functions ------------------------------------------- */

    void sdram_fadeOutAudio(uint32_t ramAddress_, uint32_t sampleSize_, uint16_t fadeOutSize_);

    /* Lcd Functions --------------------------------------------- */

    void lcd_initialize();
    void lcd_test(TestMode mode_);
    void lcd_update();
    void lcd_drawLogo(bool animate_);
    void lcd_clearLogo(bool animate_);
    void lcd_drawPage(bool animate_);
    void lcd_fadeImage(const RGB16Color* indexPtr_, const uint8_t* dataPtr_, uint8_t indexSize_, uint16_t x_, uint16_t y_, uint16_t w_, uint16_t h_, bool in_, uint8_t steps_,
                       uint16_t delay_);
    void lcd_drawLayerLabels();
    void lcd_clearPage();
    // Alert functions
    void lcd_drawAlert();
    void lcd_clearAlert();
    // Limit functions
    void lcd_drawLimitAlert();
    // Sd functions
    void lcd_drawSdDataIntro();
    void lcd_drawSdData();
    void lcd_clearSdData();
    void lcd_drawSdAlert(SdResult result_);
    void lcd_clearSdAlert();
    void lcd_drawInitSdAlert(SdResult result_);
    void lcd_clearInitSdAlert();
    // Song functions
    void lcd_drawEncoderBankTab();
    void lcd_drawSongBankTab(uint8_t bankNum_, bool mode_);
    void lcd_drawSongBankShift();
    // Menu functions
    void lcd_drawMenuIcon(Menu menu_);
    void lcd_drawEncoderBox(uint8_t encoderNum_);
    void lcd_drawFileBox(uint8_t menuTab_, FileStatus status_);
    void lcd_clearMenuTab(uint8_t menuTab_);
    void lcd_clearHeader(uint8_t menuTab_);
    void lcd_clearData(uint8_t menuTab_);
    void lcd_clearEncoderBox(uint8_t encoderNum_);
    void lcd_clearFileBox(uint8_t menuTab_);
    void lcd_clearTextBox(uint8_t menuTab_);
    void lcd_clearSignBox(uint8_t menuTab_);
    void lcd_transitionMenu();
    void lcd_transitionSelect();

    // Center panel (UI_REDESIGN.md 1, 10, 11)
    bool menu_showsSelectArrow(uint8_t menu_);
    void panel_update();
    void panel_open();
    void panel_close();
    void panel_drawTitle();
    void panel_drawInfoRow(const char* title_, const char* sub_, const char* value_);
    bool panel_buildView(panel::View& v_);
    void panel_refresh();


    // Status box (UI_REDESIGN.md 1b)
    void lcd_drawStatusBox();
    void lcd_updateStatusBox();
    void lcd_drawStatusBar(uint8_t row_, int16_t width_, RGB16Color color_, int16_t& prevWidth_, RGB16Color prevColor_);
    // GLOBAL DSP view (PANEL_FLOW): LFOs, FIL 1 / 2, EFF 1 / 2, REVERB, EQ, MIX
    bool globalFlowView = false;                                        // GLOBAL pressed again: the flow instead of the songs
    bool globalAboutView = false;                                       // long CENTER: GLOBAL · ABOUT over the layer area
    uint8_t hwVersionId = 0;                                            // PA3 at boot: 0 = open (VER 01, board Ver 09), n = VER n + 1
    uint32_t aboutIoKey = 0;                                            // IO settings the ABOUT SYNC / MIDI rows show
    bool aboutShown = false;                                            // ABOUT is on screen: the layer rows are not drawn
    volatile bool aboutKeyFlag = false, aboutActionFlag = false;        // CENTER held / held long (long-key timer)
    uint32_t flowKey[7] = {};
    uint32_t flowLfoKey[kLfoLibrarySize] = {};
    void lcd_drawFlow();
    void lcd_drawAbout();                                               // GLOBAL · ABOUT (PANEL_ABOUT)
    void lcd_aboutIoValues(char (*v_)[24]);                             // ABOUT SYNC IN / OUT, MIDI IN / OUT values
    uint32_t lcd_aboutIoKey();
    void lcd_refreshAboutIo();                                          // those four rows again after a change
    void lcd_restoreAboutArea();                                        // the layer list and M F S header back after ABOUT
    void lcd_refreshFlow();
    void lcd_drawFlowBox(uint8_t id_, bool full_);                     // full_: frame + clear (view opens), else columns only
    void lcd_drawFlowColumns(const int16_t* ys_, uint16_t x0_, uint16_t n_, uint16_t y0_, uint16_t h_, int16_t fillBase_, RGB16Color fill_, RGB16Color curve_);
    void lcd_drawFlowLfoRow(uint8_t lfoNum_, bool full_);
    void lcd_flowBoxGeometry(uint8_t id_, uint16_t& x_, uint16_t& y_, uint16_t& w_, uint16_t& h_, bool& global_);
    bool lcd_flowState(uint8_t id_, char label_[11], bool& bipolar_);
    bool lcd_flowSelected(uint8_t id_);
    float lcd_flowValue(uint8_t id_, float u_);
    uint32_t lcd_flowKey(uint8_t id_);
    uint32_t lcd_flowLfoKey(uint8_t lfoNum_);

    // Tab value bar (UI_REDESIGN.md 2)
    bool lcd_getMenuBarData(uint8_t menuTab_, int16_t& value_, int16_t& min_, int16_t& max_, int16_t& zero_);
    bool lcd_getMenuBarDataOf(uint8_t menu_, uint8_t menuTab_, int16_t& value_, int16_t& min_, int16_t& max_, int16_t& zero_);
    bool lcd_hasMenuBar(uint8_t menuTab_);
    void lcd_drawMenuBar(uint8_t menuTab_);
    void lcd_drawSelectIcon(uint8_t menuTab_, bool on_);
    void lcd_setMenuHeaderState(RGB16Color color_);
    void lcd_setMenuDataState(RGB16Color color_);
    void lcd_setMenuNumState(RGB16Color color_);
    void lcd_setMenuTextState(RGB16Color color_);
    void lcd_setMenuSignState(RGB16Color color_);
    void lcd_setLayerTabState(uint8_t layerNum_);
    // Global menu functions
    void lcd_drawGlobalMenu();
    // File menu functions
    void lcd_drawFileMenu();
    // Drumkit menu functions
    void lcd_drawDrumkitMenu();
    // FILE / DRUMKIT slot map (tabs 5-8)
    void lcd_openSlotMap();
    void lcd_closeSlotMap();
    void lcd_refreshSlotMap();
    // Mixer menu functions
    void lcd_drawMixerMenu();
    // Rhythm menu functions
    void lcd_drawRhythmMenu();
    // Metronome menu functions
    void lcd_drawMetroMenu();
    // Io menu functions
    void lcd_drawIoMenu();
    // Eq menu functions
    void lcd_drawEqMenu();
    // Filter menu functions
    void lcd_drawFilterMenu(uint8_t filterNum_);
    // Effect menu functions
    void lcd_drawEffectMenu(uint8_t effectNum_);
    // Reverb menu functions
    void lcd_drawReverbMenu();
    // Lfo menu functions
    void lcd_drawLfoMenu(uint8_t lfoNum_);
    // Layer inst menu functions
    void lcd_drawLayerInst0Menu(uint8_t layerNum_, bool graph_);
    void lcd_drawLayerInst1Menu(uint8_t layerNum_);
    void layerInst_setParam(uint8_t layerNum_, uint8_t param_, uint8_t value_);
    void layerInst_setParamLfo(uint8_t layerNum_, uint8_t param_, uint8_t lfo_);
    void layerInst_stepParam(uint8_t layerNum_, uint8_t param_, int8_t dir_, bool lfo_);

    // SONG TYPE FINE / STEP (UI_REDESIGN.md: SONG — song modu)
    uint16_t songCursor = 0;                                            // SONG grid cursor (ticks, on the layer's grid)
    bool layerBeatKeyFlag = false;                                      // long ADD held on an empty layer
    uint8_t layerBeatKeyStage = 0;                                      // next beat preset of the long ADD
    volatile uint8_t layerBeatGeneratePending = 0;                      // bit n: run preset n (set in the TIM14 isr, run in the main loop)
    void layerSong_generateBeat(uint8_t type);
    void layerSong_cancelBeatGenerate();                                // ADD + knob before long ADD drew a beat
    bool beatGraphEmpty = false;                                        // fill graph cleared, no beat drawn
    int8_t songStepBarLayer = -1;                                       // drawn grid cursor line (layer, x range)
    uint16_t songStepBarX0 = 0;
    uint16_t songStepBarX1 = 0;
    void lcd_clearSongStepBar();
    void lcd_updateSongCursor();                                        // main loop: draws the grid cursor when it changed
    uint16_t layerSong_grid(uint8_t layerNum_) const;                   // GRID: QUANTIZE step or one STEP, in ticks
    int16_t layerSong_beatInCell(uint8_t layerNum_, uint16_t start_, uint16_t grid_);
    void layerSong_cursorChanged();
    void layerSong_cursorMove(int8_t dir_);                             // LEFT / RIGHT keys
    void layerSong_levelKey(bool up_);                                  // SONG + / -: the selected beat LEVEL
    void layerSong_beatJump(bool right_);                               // LEFT / RIGHT
    void layerSong_addAtCursor();                                       // SONG ADD
    void layerSong_deleteAtCursor();                                    // SONG CLEAR
    struct SongPrevFill {
        int32_t start = -1;
        uint8_t type = 0, pattern = 0, time = 0, curve = 0;
    };
    SongPrevFill layerSong_prevFill(uint8_t layerNum_, uint16_t before_);
    void layerSong_restorePrevFill(uint8_t layerNum_, const SongPrevFill& pf_);
    uint16_t layerSong_offGridCount(uint8_t layerNum_) const;
    void layerSong_snapToSteps(uint8_t layerNum_);
    void layerSong_requestMode(uint8_t layerNum_, uint8_t mode_);      // GRID from the encoder (STEP: snap alert)
    int8_t stepSnapLayer = -1;
    char stepSnapText[28] = {0};
    // SAMPLE / SYNTH per layer (INST-1 ADD + encoder 1): the request asks first (ALERT_LAYERSOURCE), ADD sets it
    void layerInst_requestSource(uint8_t layerNum_);
    void layerInst_setSource(uint8_t layerNum_, uint8_t source_);
    void layerInst_setDefaultSources();                                 // all layers of a new project (all SAMPLE)
    int8_t sourceSwitchLayer = -1;
    char sourceSwitchText[28] = {0};
    void layerSong_setMode(uint8_t layerNum_, uint8_t mode_);
    // SONG LOOP / SHIFT (per layer, UI_REDESIGN.md "SONG LOOP"): the layer plays its own loop of songLoop steps
    // from the song start, rotated by songShift; the stored beats never change.
    uint16_t layerLoopTicks(uint8_t layerNum_) const;                   // loop length in ticks (songInterval when off)
    bool layerLooped(uint8_t layerNum_) const;                          // own loop shorter than the song, or a shift
    uint16_t layerDataPos(uint8_t layerNum_, uint16_t songPos_) const;  // song position -> position in the layer's beats
    uint16_t layerRecordInterval(uint8_t layerNum_, uint16_t songPos_) const;  // where a hit played now is stored
    uint8_t layerSong_loopSteps(uint8_t layerNum_) const;               // shown SONG LOOP (the song length when off)
    void layerSong_setLoop(uint8_t layerNum_, int16_t steps_);
    void layerSong_stepLoop(uint8_t layerNum_, int8_t dir_);
    // SONG SWING of a layer (2026-11-27, replaces LENGTH): 0 = RHYTHM SWING, else 50 - 75 % on the RHYTHM SWING GRID
    void layerSong_stepShift(uint8_t layerNum_, int8_t dir_);
    void layerSong_clampLoop(uint8_t layerNum_);                       // after MEASURE / BAR changes
    void layerSong_loopChanged(uint8_t layerNum_, bool redraw_);       // play pointer (+ song row for SONG LOOP) after a change
    void lcd_drawLoopMark(uint8_t layerNum_);                          // CYAN mark at the end of the layer's loop
    int16_t loopMarkX[kLayerLibrarySize] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};  // x of the drawn loop mark (-1 = none)
    void lcd_drawLayerInstSynthPage(uint8_t layerNum_, uint8_t page_);
    void layerInst_stepTab(uint8_t tab_, int8_t dir_, bool lfo_);
    bool layerSong_isMelodic(uint8_t layerNum_);
    void lcd_drawLayerSong_SynthGraph(uint8_t layerNum_);
    void layerSong_stepTune(int8_t dir_);                               // SONG: TUNE of the selected beat (SAMPLE / DRUM layers)
    void layerSong_stepSynth(uint8_t function_, int8_t dir_, bool add_);
    void layerSong_stepArticulation(int8_t dir_);  // ADD + GRID on a melodic layer: SLIDE / ACCENT
    // Layer song menu functions
    void lcd_drawLayerSongMenu(uint8_t layerNum_);
    void lcd_drawLayerSong_BeatFillGraphData(uint8_t layerNum_);
    // Layer tab functions
    void lcd_drawLayerTab(uint8_t layerNum_);
    void lcd_drawLayerBox(uint8_t layerNum_);
    void lcd_drawLayerTab_NumData(uint8_t layerNum_);
    void lcd_drawLayerTab_InstData(uint8_t layerNum_);
    void lcd_drawLayerTab_SourceIcon(uint8_t layerNum_);
    void lcd_drawSourceIconAt(uint16_t x_, uint16_t y_, bool synth_);  // 9 x 9 SYNTH sine in the fore colour (blank for SAMPLE)
    void lcd_drawLayerTab_Mute(uint8_t layerNum_);
    void lcd_drawLayerTab_Fill(uint8_t layerNum_);
    void lcd_drawLayerTab_Style(uint8_t layerNum_);
    // Transition functions
    void lcd_drawTransition();
    void checkMenuTransition(Menu menu_, bool mode_);
    void checkEncoderTransition(EncoderFunc function_, bool mode_);
    // Play functions
    void lcd_drawPlay();
    void lcd_drawPlayProgress();
    uint16_t lcd_playPixel(uint32_t interval_);
    void lcd_drawIcon();
    void lcd_drawCopyPaste();
    void lcd_drawCountDown();
    void lcd_clearCountDown();
    void lcd_restartPlay();
    void lcd_resetPlay();
    void lcd_drawPlayLoopDim(bool redrawn_);                            // LOOP START / END: play line outside the loop GRAY_35
    uint16_t playDimX0 = 0;                                             // dimmed part on screen: [0, playDimX0) and [playDimX1, kPlayWidth)
    uint16_t playDimX1 = kPlayWidth;
    void lcd_redrawPlay();
    void lcd_cleanEndPlay();
    void lcd_invertPlayColor();
    void lcd_resetPlayColor();
    // Song functions
    void lcd_calculateSongX();
    void lcd_drawMeasureBar();
    void lcd_drawBeat(uint8_t layerNum_, uint8_t bankNum_, uint8_t beatNum_, bool selected_);
    void lcd_clearBeat(uint8_t layerNum_, uint8_t bankNum_, uint8_t beatNum_);
    void lcd_drawSong(uint8_t layerNum_, uint8_t bankNum, bool clear_ = true);
    void lcd_clearSong(uint8_t layerNum_, uint8_t bankNum);
    void lcd_clearInterval(uint8_t layerNum_, uint8_t bankNum, uint16_t startInterval_, uint16_t endInterval_);

    /* Menu Functions -------------------------------------------- */

    void preMenuLayerClear();

    /* Global Functions ------------------------------------------ */

    void global_select(bool about_ = false);
    void global_openAbout();                                            // long CENTER: GLOBAL · ABOUT
    uint8_t hw_readVersion();                                           // PA3 (HW_VERSION) once at boot

    /* File Functions -------------------------------------------- */

    void file_select();

    void file_menuRight();
    void file_menuLeft();
    void file_menuUp();
    void file_menuDown();

    void file_newSelect();
    void file_newAction();
    void resetProjectState();
    void file_loadSelect();
    void file_loadAction();
    void file_saveSelect();
    void file_saveAction();
    void file_clearSelect();
    void file_clearAction();

    /* Drumkit Functions ----------------------------------------- */

    void drumkit_select();

    void drumkit_menuRight();
    void drumkit_menuLeft();
    void drumkit_menuUp();
    void drumkit_menuDown();

    void drumkit_newSelect();
    void drumkit_newAction();
    void resetDrumkitState();
    void drumkit_loadSelect();
    void drumkit_loadAction();
    void drumkit_saveSelect();
    void drumkit_saveAction();
    void drumkit_clearSelect();
    void drumkit_clearAction();

    /* Rhythm Functions ------------------------------------------ */

    void rhythm_select();
    void rhythm_reset();


    void rhythm_setTempo(uint8_t tempo_);
    void rhythm_setTempoFine(float tempoFine_);
    uint16_t rhythm_tempoShown10() const {
        // BPM x 10 for the screen: the filtered value while slaved to an external clock, else the set tempo
        return (io.sync.slaveMode && (rhythm.tempoShownFine > 0.0f)) ? rhythm.tempoShown10 : (uint16_t)(rhythm.tempoFine * 10.0f + 0.5f);
    }
    void rhythm_setMeasure(uint8_t measure_);
    void rhythm_setBar(uint8_t bar_);
    void rhythm_setQuantize(uint8_t quantize_);

    /* Mixer Functions ------------------------------------------- */

    void mixer_select();
    void mixer_reset();


    void mixer_setMasterVolume(uint8_t volume_);
    void mixer_setHpVolume(uint8_t volume_);
    void mixer_setLoVolume(uint8_t volume_);
    void mixer_setLiVolume(uint8_t volume_);
    void mixer_setLiIn(uint8_t mode_);
    void mixer_setPan(uint8_t pan_);
    void mixer_setLimiter(uint8_t limiter_);
    void mixer_setNormalize(bool active_);

    void mixer_setMasterMute(bool mute_);
    void mixer_setHpMute(bool mute_);
    void mixer_setLoMute(bool mute_);
    void mixer_setLiMute(bool mute_);
    void mixer_setMuteOf(uint8_t function_, bool mute_);
    bool mixer_muteOf(uint8_t function_) const;
    void rhythm_setLockOf(uint8_t function_, bool lock_);

    void mixer_masterVolumeTransition(float volumeFloat_);
    void mixer_panTransition(float volumeLeftFloat_, float volumeRightFloat_);
    void mixer_calculateMasterVolumeTransition();
    void mixer_calculatePanTransition();

    /* Metronome Functions --------------------------------------- */

    void metro_select();
    void metro_reset();


    void metro_setActive(uint8_t mode_);
    void metro_setPrecount(uint8_t precount_);
    void metro_setAccent(uint8_t accent_);
    void metro_setRate(uint8_t rate_);
    void metro_setPitch(uint8_t pitch_);
    void metro_setReverb(uint8_t reverb_);
    void metro_trigger(uint8_t barMeasure_, float level_);
    uint8_t metro_tick(uint16_t position_);
    void rhythm_stepTempoTenth(int8_t dir_);
    void rhythm_setSwing(uint8_t swing_);
    void rhythm_setSwingGrid(uint8_t grid_);
    void rhythm_setLoop(uint8_t start_, uint8_t end_);
    void rhythm_resyncPlayPointers();
    void rhythm_resetGroove();
    void rhythm_calculateLoop();
    void rhythm_calculateSwing();
    uint16_t swingInterval(uint8_t layerNum_, uint16_t interval_) const;    // with the layer's own SWING offset
    uint16_t unswingInterval(uint8_t layerNum_, uint16_t interval_) const;
    uint16_t loopStartInterval = 0;                                     // LOOP START / END as play intervals
    uint16_t loopEndInterval = kMeasureInterval * kInitialMeasure * kInitialBar;
    uint16_t swingGridTicks = 200;                                      // SWING GRID (ticks) and offset of its 2nd step
    uint16_t swingOffsetTicks = 0;                                      // of RHYTHM SWING
    uint16_t swingOffsetLayer[kLayerLibrarySize] = {0};                 // per layer: its SONG SWING, or RHYTHM SWING when 0
    void metro_setSample(uint8_t sample_);
    void metro_setVolume(uint8_t volume_);

    void metro_volumeTransition(float volumeFloat);
    void metro_calculateVolumeTransition();

    /* Io Functions ---------------------------------------------- */

    void io_select();
    void io_reset();


    void io_setSyncIn(uint8_t mode_);
    void io_setSyncOut(uint8_t mode_);
    void io_setSyncInPpqn(uint8_t ppqnIdx_);
    void io_setSyncOutPpqn(uint8_t ppqnIdx_);
    void io_setMidiIn(uint8_t mode_);
    void io_setMidiOut(uint8_t mode_);
    void io_setMidiInChannel(uint8_t channel_);
    void io_setMidiOutChannel(uint8_t channel_);

    /* Eq Functions ---------------------------------------------- */

    void eq_select();
    void eq_reset();


    void eq_setActive(bool active_);
    void eq_setQ(uint8_t q_);
    void eq_setFreqLowShelf(uint8_t freq_);
    void eq_setGainLowShelf(uint8_t gain_);
    void eq_setFreqHighShelf(uint8_t freq_);
    void eq_setGainHighShelf(uint8_t gain_);
    void eq_setFreqPeak(uint8_t peakNum_, uint8_t freq_);
    void eq_setGainPeak(uint8_t peakNum_, uint8_t gain_);

    void eq_genTransition(EqTransitionMode mode_, bool activeActive_, bool targetActive_);
    void eq_calculateActiveTransition();

    /* Filter Functions ------------------------------------------ */

    void filter_select(uint8_t filterNum_);
    void filter_reset(uint8_t filterNum_);


    void filter_setActive(uint8_t filterNum_, bool active_);
    void filter_setType(uint8_t filterNum_, uint8_t type_);
    void filter_setSlope(uint8_t filterNum_, uint8_t slope_);
    void filter_setFrequency(uint8_t filterNum_, uint8_t freq_);
    void filter_setResonance(uint8_t filterNum_, uint8_t res_);
    void filter_setDrive(uint8_t filterNum_, uint8_t drive_);
    void filter_setEnv(uint8_t filterNum_, int8_t env_);
    void filter_setMix(uint8_t filterNum_, uint8_t mix_);

    void filter_genTransition(uint8_t filterNum_, FilterTransitionMode mode_, bool activeActive_, bool targetActive_, uint8_t activeType_, uint8_t targetType_);
    void filter_mixTransition(uint8_t filterNum_, float dryFloat, float wetFloat);
    void filter_calculateGenTransition(uint8_t filterNum_);
    void filter_calculateMixTransition(uint8_t filterNum_);

    /* Effect Functions ------------------------------------------ */

    void effect_select(uint8_t effectNum_);
    void effect_reset(uint8_t effectNum_);


    void effect_setActive(uint8_t effectNum_, bool active_);
    void effect_setType(uint8_t effectNum_, uint8_t type_);
    void effect_setAData(uint8_t effectNum_, uint8_t subEffectNum_, uint8_t aData_);
    void effect_setBData(uint8_t effectNum_, uint8_t subEffectNum_, uint8_t bData_);
    void effect_setCData(uint8_t effectNum_, uint8_t subEffectNum_, uint8_t cData_);
    void effect_setDData(uint8_t effectNum_, uint8_t subEffectNum_, uint8_t dData_);
    void effect_setEData(uint8_t effectNum_, uint8_t subEffectNum_, uint8_t eData_);
    void effect_setFData(uint8_t effectNum_, uint8_t subEffectNum_, uint8_t fData_);

    void effect_genTransition(uint8_t effectNum_, EffectTransitionMode mode_, bool activeActive_, bool targetActive_, uint8_t activeType_, uint8_t targetType_);
    void effect_mixTransition(uint8_t effectNum_, float dryFloat_, float wetFloat_);
    void effect_calculateGenTransition(uint8_t effectNum_);
    void effect_calculateMixTransition(uint8_t effectNum_);
    void effect_updateMixFloats(uint8_t effectNum_);

    void effect_cleanMemory(uint8_t effectNum_, uint8_t type_);

    /* Reverb Functions ------------------------------------------ */

    void reverb_select();
    void reverb_reset();


    void reverb_setActive(bool active_);
    void reverb_setSize(uint8_t size_);
    void reverb_setDecay(uint8_t decay_);
    void reverb_setDamping(uint8_t damping_);
    void reverb_setPreDelay(uint8_t preDelay_);
    void reverb_setSurround(uint8_t surround_);
    void reverb_setMix(uint8_t mix_);
    void reverb_setLowCut(uint8_t lowCut_);

    void reverb_genTransition(ReverbTransitionMode mode_, bool activeActive_, bool targetActive_);
    void reverb_mixTransition(float dryFloat, float wetFloat);
    void reverb_calculateGenTransition();
    void reverb_calculateMixTransition();

    /* Lfo Functions --------------------------------------------- */

    void lfo_select(uint8_t lfoNum_);
    void lfo_reset(uint8_t lfoNum_);


    void lfo_setActive(uint8_t lfoNum_, uint8_t active_);
    void lfo_setType(uint8_t lfoNum_, uint8_t type_);
    void lfo_setRate(uint8_t lfoNum_, uint8_t rate_);
    void lfo_setPhase(uint8_t lfoNum_, uint8_t phase_);
    void lfo_setInvert(uint8_t lfoNum_, bool invert_);
    void lfo_setDepth(uint8_t lfoNum_, uint8_t depth_);
    void lfo_setShape(uint8_t lfoNum_, uint8_t shape_);
    void lfo_setJitter(uint8_t lfoNum_, uint8_t jitter_);

    void lfo_copy();
    void lfo_paste();

    /* Layer Functions ------------------------------------------- */

    void layer_playBeat(uint8_t layerNum_, float fillVolMultiplier_, const Beat* beat_ = nullptr,
                        uint16_t beatTicks_ = 0, uint8_t midiPitchPlusOne_ = 0);
    void midi_audioNoteOn(uint8_t layerNum_, uint8_t midiPitchPlusOne_);
    void melodic_toggle();
    void progression_show(bool open);
    void progression_stepControl(uint8_t control, int8_t direction);
    const char* progression_blocker();
    void progression_apply();
    void melodic_stepControl(uint8_t control_, int8_t direction_);
    void harmonyResolveSource();
    uint16_t harmonySources();
    bool harmonySourceEligible(int source);
    uint16_t harmonyPreviewStep(uint8_t source, uint16_t position, bool allowFuture = true);
    void harmonyResetRoutes();
    void harmonySeedSteps();
    uint16_t harmonySourceStep(bool playing);
    void harmonyClearSteps();
    void melodic_triggerPad(uint8_t pad_);
    void melodic_clearMidiHits();
    void melodic_trigger(uint8_t layerNum_, const melodic::Note& note_, bool audition_ = false, const melodic::MidiHit* hit_ = nullptr);
    melodic::MidiHit melodic_captureHit(uint8_t layer, uint8_t pitch);
    void melodic_markMonitored(uint8_t layer, uint8_t bank, uint16_t position, bool wrap);
    bool melodic_consumeMonitored(uint8_t layer, uint16_t position);
    void melodic_clearMonitored();
    void melodic_refreshPadLeds();
    melodic::Note melodic_padNote(uint8_t pad, uint16_t guide);
    void harmony_stepControl(uint8_t control, int8_t direction);

    /* Layer Inst Functions -------------------------------------- */

    void layerInst_select(uint8_t layerNum_);
    void layerInst_reset(uint8_t layerNum_);


    void layerInst_setInstSelected(uint8_t layerNum_, int16_t inst_);
    void layerInst_setInstLoaded(uint8_t layerNum_);
    void layerInst_setSampleSelected(uint8_t layerNum_, int16_t sample_);
    void layerInst_setSampleLoaded(uint8_t layerNum_);
    void layerInst_clearSampleSector(uint8_t sectorNum_);

    void layerInst_setLevel(uint8_t layerNum_, uint8_t level_);
    void layerInst_setPitch(uint8_t layerNum_, uint8_t pitch_);
    void layerInst_setDirection(uint8_t layerNum_, uint8_t direction_);
    void layerInst_setResolution(uint8_t layerNum_, uint8_t resolution_);
    void layerInst_setStart(uint8_t layerNum_, uint8_t start_);
    void layerInst_setEnd(uint8_t layerNum_, uint8_t end_);
    void layerInst_setStartEnd(uint8_t layerNum_, uint8_t start_, uint8_t end_);
    void layerInst_setTiming(uint8_t layerNum_, uint8_t timing_);
    void layerInst_setProbability(uint8_t layerNum_, uint8_t probability_);

    void layerInst_setLfoLevel(uint8_t layerNum_, uint8_t lfo_);
    void layerInst_setLfoPitch(uint8_t layerNum_, uint8_t lfo_);
    void layerInst_setLfoDirection(uint8_t layerNum_, uint8_t lfo_);
    void layerInst_setLfoResolution(uint8_t layerNum_, uint8_t lfo_);
    void layerInst_setLfoStart(uint8_t layerNum_, uint8_t lfo_);
    void layerInst_setLfoEnd(uint8_t layerNum_, uint8_t lfo_);
    void layerInst_setLfoTiming(uint8_t layerNum_, uint8_t lfo_);
    void layerInst_setLfoProbability(uint8_t layerNum_, uint8_t lfo_);

    void layerInst_setEq(uint8_t layerNum_, uint8_t eq_);
    void layerInst_setFilter(uint8_t layerNum_, uint8_t filter_);
    void layerInst_setEffect(uint8_t layerNum_, uint8_t effect_);
    void layerInst_setReverb(uint8_t layerNum_, uint8_t reverb_);

    void layerInst_calculateMixMode(uint8_t layerNum_);

    void layerInst_setMute(uint8_t layerNum_, bool mute_);
    void layerInst_setFill(uint8_t layerNum_, bool fill_);
    void layerInst_setStyle(uint8_t layerNum_, bool style_);

    void layerInst_copy();
    void layerInst_paste();

    /* Layer Song Functions -------------------------------------- */

    void layerSong_select(uint8_t layerNum_, uint8_t bankNum_);
    void layerSong_reset(uint8_t layerNum_, uint8_t bankNum_);

    void layerSong_menuRight();
    void layerSong_menuLeft();
    void layerSong_menuUp(uint8_t tab_);
    void layerSong_menuDown(uint8_t tab_);


    void layerSong_setBeat(uint8_t layerNum_, uint8_t bankNum_, uint16_t interval_, uint8_t fillType_, uint8_t fillPattern_,
                           uint8_t fillTime_, uint8_t fillLevel_, bool selected_, bool quantize_ = true,
                           uint8_t level_ = kBeatLevelMax, const melodic::Note* pitch_ = nullptr, bool monitored_ = false,
                           const melodic::MidiHit* capture_ = nullptr);
    void layerSong_setSelectedBeatFill(uint8_t fillType_, uint8_t fillPattern_, uint8_t fillTime_, uint8_t fillLevel_);
    void layerSong_setSelectedBeatFillTime(uint8_t fillTime_);
    void layerSong_applyFillSpan(uint8_t layerNum_);                    // STEP: fills span one step (SONG MODE change)
    void layerSong_setSelectedBeatLevel(uint8_t level_);
    void layerSong_setSelectedBeatFillLevel(uint8_t fillLevel_);
    void layerSong_shiftSelectedBeat(bool direction_);
    void layerSong_resetSelectedBeat();
    void layerSong_resetBeats(uint8_t layerNum_, uint8_t bankNum_, uint16_t startInterval_);
    void layerSong_resetAllBeats(uint8_t layerNum_, uint8_t bankNum_);
    void layerSong_quantizeActiveBeats(uint8_t layerNum_, uint8_t bankNum_);
    void layerSong_arrangeActiveBeats(uint8_t layerNum_, uint8_t bankNum_, bool duplicate_, bool collect_, bool sort_, bool lastFill_);
    void layerSong_calculateLastActiveBeatNum(uint8_t layerNum_, uint8_t bankNum_);
    void layerSong_calculatePlayBeatNum(uint8_t layerNum_, uint8_t bankNum_, uint16_t playInterval_);
    void layerSong_calculateBeatFill(uint8_t layerNum_, uint8_t bankNum_, uint8_t beatNum_, uint8_t fillType_, uint8_t fillPattern, uint8_t fillTime_, uint8_t fillLevel_);
    void layerSong_calculateBeatFillTime(uint8_t layerNum_, uint8_t bankTab_, uint8_t beatNum_, uint8_t fillTime_);
    void layerSong_calculateBeatFillLevel(uint8_t layerNum_, uint8_t bankTab_, uint8_t beatNum_, uint8_t fillLevel_);

    void layerSong_copy();
    void layerSong_paste();

    void layerSong_selectBank(uint8_t bankNum_);
    void layerSong_triggerBank(uint8_t bankNum_);

    /* Play Functions -------------------------------------------- */

    void record();
    void play();
    void transport_enterLoop();
    void transport_startClocks(bool songStarts_);
    void transport_syncOutFirstPulse();
    void transport_syncOutSongStart();
    void transport_restartFromStart();
    void transport_cancelStop();
    void transport_sendMidiStart();
    bool transport_halt();                                              // STOP / RESET: transport + precount flags off atomically; true: a precount ran
    void stop();
    void reset();

    void triggerStop();
    void triggerReset();

    /* Audio Functions ------------------------------------------- */

    void processAudioBlock(uint32_t* inputBuffer_, uint32_t* outputBuffer_);   // I2S DMA interrupt, one 32-sample block
    void audio_initialize();                                                    // start values of the DSP state (first block)
    void audio_buildTables();                                                   // DSP tables in DTCM (boot, main loop context)
    bool audio_lineIn(const uint32_t* inputBuffer_, float* out_);
    bool audio_metronome(float* out_);
    bool audio_sampleVoice(uint8_t layerNum_, float* out_);
    bool audio_synthVoice(uint8_t voiceNum_, float* out_);
    void audio_output(const float* left_, const float* right_, uint32_t* outputBuffer_);

    float lfo_offset(uint8_t lfoAssign_);                                       // (value - 0.5) x DEPTH of an assigned LFO, SHAPE / INVERT / JITTER included (a new JITTER draw)
    float lfo_value(uint8_t lfoAssign_, float jitter_);                         // continuous read in the audio path: the smoothed wave (25 ms) + a given JITTER draw (-1..1)
    float lfo_wave(uint8_t lfoNum_, bool hold_);
    float lfo_scale(uint8_t lfoAssign_);                                        // module LFO: factor 1 - DEPTH x (1 - wave), 1 when none (the value moves between (1 - DEPTH) x value and value)                                // wave 0..1 at the LFO position (SHAPE, INVERT); hold_: RANDOM as 8 steps per cycle
    bool lfoLive(uint8_t lfoAssign_) const { return (lfoAssign_ > 0) && (lfoAssign_ <= kLfoLibrarySize) && lfoLibrary[lfoAssign_ - 1].active; }
    void synth_trigger(uint8_t layerNum_, float fillVolMultiplier_, const Beat* beat_, uint16_t beatTicks_,
                       uint8_t midiPitchPlusOne_);
    bool layerIsSynth(uint8_t layerNum_) const { return (layerNum_ < kLayerLibrarySize) && (layerLibrary[layerNum_].source == LAYER_SYNTH); }
    bool layerPlayable(uint8_t layerNum_) const { return layerIsSynth(layerNum_) || layerLibrary[layerNum_].samplePlay; }

    /* Interrupt Functions --------------------------------------- */

    void interruptPlay();
    void interruptPlayTick();                                           // one sequencer tick (interruptPlay runs it, with the ticks missed in a SeqHold)

    void interruptMidiTxClock();
    bool enqueueMidiClock();                                            // MIDI clock (0xF8): sent before the queued messages
    void startMidiTx();

    void interruptSyncInPulse();
    uint32_t io_syncTimeoutMs() const;                                  // SYNC IN: no pulse this long = the master stopped
    void io_syncCheckTimeout();                                         // main loop: CLOCK stops when the pulses stop
    void interruptSyncInGate();

    void interruptTransition();

    void interruptSystemPreset();
    void interruptEncoderPreset();

    void interruptEncoderRead(uint8_t encoder_);

    void interruptFuncButtonRead();

    void interruptLayerKeypadRead();
    void interruptLeftKeypadRead();
    void interruptRightKeypadRead();

    void interruptUpKeyRead();
    void interruptDownKeyRead();
    void interruptKeypadI2cError() { keypadReadError = true; }
    void interruptLongKeyRead();

    void interruptText();
    void interruptLedEq();
    void interruptSd();
    void interruptBeatSync();
    void interruptLimitAlert();

    /* Debug Functions ------------------------------------------- */

    inline void check(int32_t num_, bool side_, uint8_t line_) {
        uint16_t xPos;
        uint16_t yPos = 30 + (line_ * 10);

        switch (side_) {
            case 0:
                lcd.setAlignment(LEFT);
                xPos = 30;
                break;

            case 1:
                lcd.setAlignment(RIGHT);
                xPos = 930;
                break;
        }

        lcd.setFont(FONT_05x07);
        lcd.setForeColor(WHITE);
        lcd.setBackColor(BLACK);

        lcd.drawNumber(num_, 8, xPos, yPos);
    }
};

// clang-format on

#endif
