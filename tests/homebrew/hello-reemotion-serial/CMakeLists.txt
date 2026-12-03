cmake_minimum_required(VERSION 3.20)

project(HelloReEmotionSerial LANGUAGES CXX ASM)

if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR
        "Configure this standalone homebrew with $PS2DEV/share/ps2dev.cmake."
    )
endif()

add_executable(hello_reemotion_serial main.cpp startup.S)
set_target_properties(hello_reemotion_serial PROPERTIES
    OUTPUT_NAME "hello-reemotion-serial"
    SUFFIX ".elf"
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_compile_options(hello_reemotion_serial PRIVATE
    -G0 -fno-pic -mno-abicalls
    "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-ffreestanding;-fno-exceptions;-fno-rtti;-fno-unwind-tables;-fno-asynchronous-unwind-tables>"
)
# Keep the PS2DEV linker script, but replace its normal CRT/library startup.
target_link_options(hello_reemotion_serial PRIVATE
    -nostdlib -G0 -fno-pic -mno-abicalls
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/hello-reemotion-serial.map"
)
