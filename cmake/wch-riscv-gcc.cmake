set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR riscv32)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(WCH_TOOLCHAIN_ROOT "$ENV{WCH_TOOLCHAIN_ROOT}" CACHE PATH
    "WCH GCC15 directory containing bin/riscv32-wch-elf-gcc")
set(_wch_toolchain_hints)
if(WCH_TOOLCHAIN_ROOT)
    list(APPEND _wch_toolchain_hints "${WCH_TOOLCHAIN_ROOT}/bin")
endif()
# Also recognize this computer's existing MounRiver installation.
foreach(_downloads IN ITEMS "下载" "Downloads")
    list(APPEND _wch_toolchain_hints
        "$ENV{HOME}/${_downloads}/MRS_Toolchain_Linux_X64_V240/Toolchain/RISC-V Embedded GCC15/bin")
endforeach()

find_program(WCH_GCC NAMES riscv32-wch-elf-gcc
    HINTS ${_wch_toolchain_hints} REQUIRED
    DOC "WCH GCC15 C compiler")
get_filename_component(_wch_bin "${WCH_GCC}" DIRECTORY)

set(CMAKE_C_COMPILER "${WCH_GCC}")
set(CMAKE_ASM_COMPILER "${WCH_GCC}")
find_program(CMAKE_AR NAMES riscv32-wch-elf-ar
    HINTS "${_wch_bin}" NO_DEFAULT_PATH REQUIRED)
find_program(CMAKE_RANLIB NAMES riscv32-wch-elf-ranlib
    HINTS "${_wch_bin}" NO_DEFAULT_PATH REQUIRED)
find_program(CMAKE_OBJCOPY NAMES riscv32-wch-elf-objcopy
    HINTS "${_wch_bin}" NO_DEFAULT_PATH REQUIRED)
find_program(CMAKE_SIZE NAMES riscv32-wch-elf-size
    HINTS "${_wch_bin}" NO_DEFAULT_PATH REQUIRED)

list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES WCH_TOOLCHAIN_ROOT WCH_GCC)
