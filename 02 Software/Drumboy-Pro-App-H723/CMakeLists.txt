cmake_minimum_required(VERSION 3.20)
project(DrumboyProApp LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXECUTABLE_SUFFIX ".elf")

file(GLOB_RECURSE APP_SOURCES CONFIGURE_DEPENDS
    "Core/Src/*.c" "Core/Src/*.cpp"
    "Core/Library/*.c" "Core/Library/*.cpp"
    "common/*.c" "common/*.cpp"
    "FATFS/*.c"
    "Middlewares/Third_Party/FatFs/src/*.c"
    "Drivers/STM32H7xx_HAL_Driver/Src/*.c")
list(APPEND APP_SOURCES "Core/Startup/startup_stm32h723zgtx.s")

add_executable(Drumboy-Pro-App-H723 ${APP_SOURCES})
target_include_directories(Drumboy-Pro-App-H723 PRIVATE
    Core/Inc FATFS/Target FATFS/App
    Drivers/STM32H7xx_HAL_Driver/Inc Drivers/STM32H7xx_HAL_Driver/Inc/Legacy
    Middlewares/Third_Party/FatFs/src
    Drivers/CMSIS/Device/ST/STM32H7xx/Include Drivers/CMSIS/Include
    Core/Library/Global Core/Library/Dac Core/Library/Controller Core/Library/Panel common)
target_compile_definitions(Drumboy-Pro-App-H723 PRIVATE
    USE_PWR_LDO_SUPPLY USE_HAL_DRIVER STM32H723xx)
target_compile_options(Drumboy-Pro-App-H723 PRIVATE
    -mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard
    -ffunction-sections -fdata-sections
    $<$<COMPILE_LANGUAGE:C,CXX>:-Ofast>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-use-cxa-atexit>)
target_link_options(Drumboy-Pro-App-H723 PRIVATE
    -mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard
    -T${CMAKE_CURRENT_SOURCE_DIR}/STM32H723ZGTX_FLASH.ld
    -specs=nano.specs -specs=nosys.specs
    -Wl,--gc-sections
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/Drumboy-Pro-App-H723.map)
target_link_libraries(Drumboy-Pro-App-H723 PRIVATE m)

add_custom_command(TARGET Drumboy-Pro-App-H723 POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary
            $<TARGET_FILE:Drumboy-Pro-App-H723>
            ${CMAKE_CURRENT_BINARY_DIR}/Drumboy-Pro-App-H723.bin
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:Drumboy-Pro-App-H723>
    VERBATIM)
