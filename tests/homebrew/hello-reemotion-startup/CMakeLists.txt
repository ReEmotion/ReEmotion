cmake_minimum_required(VERSION 3.20)
project(HelloReEmotionStartup LANGUAGES C ASM)
if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR "Use the independent PS2DEV CMake toolchain.")
endif()
execute_process(COMMAND "${CMAKE_C_COMPILER}" -print-file-name=crt0.o
    OUTPUT_VARIABLE SDK_CRT0 OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
if(NOT EXISTS "${SDK_CRT0}" OR SDK_CRT0 STREQUAL "crt0.o")
    message(FATAL_ERROR "The PS2DEV compiler must provide crt0.o.")
endif()
add_executable(hello_reemotion_startup main.c syscalls.S ../common/serial_io.S "${SDK_CRT0}")
set_target_properties(hello_reemotion_startup PROPERTIES
    OUTPUT_NAME hello-reemotion-startup SUFFIX .elf C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_compile_options(hello_reemotion_startup PRIVATE -G0 -fno-pic -mno-abicalls
    "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-ffreestanding;-fno-builtin;-fno-unwind-tables;-fno-asynchronous-unwind-tables>")
target_link_options(hello_reemotion_startup PRIVATE -nostdlib -G0 -fno-pic -mno-abicalls
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/hello-reemotion-startup.map")
