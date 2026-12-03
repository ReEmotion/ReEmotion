cmake_minimum_required(VERSION 3.20)
project(GsCeiling LANGUAGES CXX ASM)
if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
  message(FATAL_ERROR "Use $PS2DEV/share/ps2dev.cmake for this standalone fixture.")
endif()
add_executable(gs_ceiling main.cpp checkpoints.S
  ../hello-reemotion-serial/startup.S ../common/serial_io.S)
set_target_properties(gs_ceiling PROPERTIES OUTPUT_NAME gs-ceiling SUFFIX .elf
  CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(gs_ceiling PRIVATE -G0 -fno-pic -mno-abicalls
  "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-Werror;-ffreestanding;-fno-builtin;-fno-exceptions;-fno-rtti;-fno-unwind-tables;-fno-asynchronous-unwind-tables>")
target_link_options(gs_ceiling PRIVATE -nostdlib -G0 -fno-pic -mno-abicalls
  "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/gs-ceiling.map")
target_link_libraries(gs_ceiling PRIVATE gcc)
