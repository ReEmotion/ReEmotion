cmake_minimum_required(VERSION 3.20)
project(HelloReEmotionCop1 LANGUAGES CXX ASM)
if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR "Configure this standalone homebrew with $PS2DEV/share/ps2dev.cmake.")
endif()
add_executable(hello_reemotion_cop1 main.S ../common/serial_io.S
    ../hello-reemotion-serial/startup.S)
set_target_properties(hello_reemotion_cop1 PROPERTIES
    OUTPUT_NAME "hello-reemotion-cop1" SUFFIX ".elf")
target_compile_options(hello_reemotion_cop1 PRIVATE -G0 -fno-pic -mno-abicalls)
target_link_options(hello_reemotion_cop1 PRIVATE -nostdlib -G0 -fno-pic -mno-abicalls
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/hello-reemotion-cop1.map")
