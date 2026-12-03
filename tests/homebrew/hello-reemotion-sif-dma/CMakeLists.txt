cmake_minimum_required(VERSION 3.20)
project(HelloReEmotionSifDma LANGUAGES CXX ASM)
if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR "Configure this standalone homebrew with $PS2DEV/share/ps2dev.cmake.")
endif()
add_executable(hello_reemotion_sif_dma main.cpp syscalls.S
    ../common/serial_io.S ../hello-reemotion-serial/startup.S)
set_target_properties(hello_reemotion_sif_dma PROPERTIES
    OUTPUT_NAME "hello-reemotion-sif-dma" SUFFIX ".elf"
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(hello_reemotion_sif_dma PRIVATE -G0 -fno-pic -mno-abicalls
    $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-ffreestanding;-fno-exceptions;-fno-rtti;-fno-unwind-tables;-fno-asynchronous-unwind-tables>)
target_link_options(hello_reemotion_sif_dma PRIVATE -nostdlib -G0 -fno-pic -mno-abicalls
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/hello-reemotion-sif-dma.map")
