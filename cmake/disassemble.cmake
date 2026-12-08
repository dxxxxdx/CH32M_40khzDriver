# 通过 CMake 保存标准输出，兼容工具路径中的空格，不依赖 shell 重定向。
execute_process(
    COMMAND "${OBJDUMP_EXECUTABLE}" --disassemble --source --line-numbers --demangle
        "${ELF_FILE}"
    OUTPUT_FILE "${ASM_FILE}"
    RESULT_VARIABLE objdumpResult
    ERROR_VARIABLE objdumpError
)

if(NOT objdumpResult STREQUAL "0")
    file(REMOVE "${ASM_FILE}")
    message(FATAL_ERROR "Failed to generate ${ASM_FILE}: ${objdumpResult}\n${objdumpError}")
endif()
