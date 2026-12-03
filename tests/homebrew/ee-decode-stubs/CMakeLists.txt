cmake_minimum_required(VERSION 3.20)
project(EeDecodeStubs LANGUAGES CXX ASM)

if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR "Configure this standalone fixture with $PS2DEV/share/ps2dev.cmake.")
endif()

add_library(ee_decode_stubs OBJECT stubs.S)
target_compile_options(ee_decode_stubs PRIVATE -march=r5900 -G0 -fno-pic -mno-abicalls -Wa,-O0)
# Export CMake's actual object path instead of assuming its internal directory layout.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/stubs-objects-$<CONFIG>.txt"
    CONTENT "$<JOIN:$<TARGET_OBJECTS:ee_decode_stubs>,\n>\n")
