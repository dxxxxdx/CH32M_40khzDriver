cmake_minimum_required(VERSION 3.20)

# Select the cross compiler before CMake enables any languages.
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/cmake/wch-riscv-gcc.cmake"
        CACHE FILEPATH "WCH RISC-V toolchain")
endif()

project(CH32M_40khzDriver LANGUAGES C ASM)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "Use an out-of-source build: cmake -S . -B build")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE MinSizeRel CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Match the MounRiver GCC15 project: RV32IMC + bit operations + WCH XW.
set(CH32M_ARCH_FLAGS
    -march=rv32imc_zba_zbb_zbc_zbs_xw
    -mabi=ilp32
    -msmall-data-limit=8
)

file(GLOB USER_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/User/*.c")
file(GLOB PERIPHERAL_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Peripheral/src/*.c")

add_executable(${PROJECT_NAME}
    main.c
    Startup/startup_ch32m030.S
    Core/core_riscv.c
        ${USER_SOURCES}
    ${PERIPHERAL_SOURCES}
    BSP/BSP_Clock.c
    BSP/BSP_UART.c
    BSP/BSP_GateDriver.c
    BSP/BSP_AnalogDevice/BSP_OPA.c
    BSP/BSP_AnalogDevice/BSP_SourceVoltageDetect.c
    BSP/BSP_PD.c
    log/log.c
    log/log_ch32.c
    BrickDefender/BrickDefender.c
    BrickDefender/BrickDefender.h
    BSP/BSP_Init.c
    BSP/BSP_Init.h
        BSP/BSP_AnalogDevice/BSP_CurrentDetect.c
        BSP/BSP_AnalogDevice/BSP_CurrentDetect.h
        PowerLocker/PowerLocker.c
        PowerLocker/PowerLocker.h
        BSP/BSP_FaultLog.c
        PowerLocker/PowerList.c
        PowerLocker/PowerList.h
        PowerLocker/PowerManager.c
        PowerLocker/PowerManager.h
        PowerLocker/PowerFrame.c
        PowerLocker/PowerManager_ch32.c
)
set_target_properties(${PROJECT_NAME} PROPERTIES
    SUFFIX ".elf"
    C_STANDARD 99
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS YES
)

target_include_directories(${PROJECT_NAME} PRIVATE
    Core
    Debug
    User
    BSP
    log
    BrickDefender
    Peripheral/inc
    Startup
)
target_compile_options(${PROJECT_NAME} PRIVATE
    ${CH32M_ARCH_FLAGS}
    -Og
    -g
    -gdwarf-4
    -ffunction-sections
    -fdata-sections
    -fno-common
    -fsigned-char
    "$<$<COMPILE_LANGUAGE:C>:-Wunused;-Wuninitialized>"
)

set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/Ld/Link.ld")
set(DISASSEMBLY_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/disassemble.cmake")
set_property(TARGET ${PROJECT_NAME} APPEND PROPERTY LINK_DEPENDS
    "${LINKER_SCRIPT}" "${DISASSEMBLY_SCRIPT}")
target_link_options(${PROJECT_NAME} PRIVATE
    ${CH32M_ARCH_FLAGS}
    -nostartfiles
    --specs=nano.specs
    --specs=nosys.specs
    "-T${LINKER_SCRIPT}"
    -Wl,--gc-sections
    -Wl,--print-memory-usage
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.map"
)

add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND "${CMAKE_OBJCOPY}" -O ihex
        "$<TARGET_FILE:${PROJECT_NAME}>"
        "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.hex"
    COMMAND "${CMAKE_OBJCOPY}" -O binary
        "$<TARGET_FILE:${PROJECT_NAME}>"
        "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.bin"
    COMMAND "${CMAKE_COMMAND}"
        "-DOBJDUMP_EXECUTABLE:FILEPATH=${CMAKE_OBJDUMP}"
        "-DELF_FILE:FILEPATH=$<TARGET_FILE:${PROJECT_NAME}>"
        "-DASM_FILE:FILEPATH=${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.asm"
        -P "${DISASSEMBLY_SCRIPT}"
    COMMAND "${CMAKE_SIZE}" "$<TARGET_FILE:${PROJECT_NAME}>"
    BYPRODUCTS
        "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.hex"
        "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.bin"
        "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.asm"
        "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.map"
    COMMENT "Generating HEX/BIN/ASM and reporting firmware size"
    VERBATIM
)

find_program(EANALY_EXECUTABLE NAMES eanaly)
if(EANALY_EXECUTABLE)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND "${EANALY_EXECUTABLE}" "$<TARGET_FILE:${PROJECT_NAME}>"
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        BYPRODUCTS
            "${CMAKE_CURRENT_BINARY_DIR}/elf_layout_output/symbols.csv"
            "${CMAKE_CURRENT_BINARY_DIR}/elf_layout_output/sections.csv"
        COMMENT "Exporting ELF symbol and section tables with eanaly"
        VERBATIM
    )
endif()
