cmake_minimum_required(VERSION 3.20)
project(HomebrewVu0 LANGUAGES CXX ASM)
if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR "Configure this standalone homebrew with $PS2DEV/share/ps2dev.cmake.")
endif()
find_program(DVP_AS NAMES dvp-as HINTS "$ENV{PS2DEV}/dvp/bin" REQUIRED)
find_program(DVP_OBJCOPY NAMES dvp-objcopy HINTS "$ENV{PS2DEV}/dvp/bin" REQUIRED)

# One EE executable uploads and runs each independent MicroMem program in turn.
# Keep raw microprogram outputs available to isolated decoder/interpreter tests.
set(VU_GROUPS arithmetic smoke control memory upper q flags random transfers ccr macro)
set(VU_SOURCES main.cpp ../common/serial_io.S ../hello-reemotion-serial/startup.S)
foreach(VU_GROUP IN LISTS VU_GROUPS)
    if(VU_GROUP STREQUAL "smoke")
        set(VU_STEM vector_add)
    else()
        set(VU_STEM "${VU_GROUP}")
    endif()
    set(VU_BINARY "${CMAKE_CURRENT_BINARY_DIR}/${VU_STEM}.bin")
    set(VU_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/${VU_STEM}.o")
    set(VU_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/${VU_GROUP}/${VU_STEM}.vsm")
    add_custom_command(OUTPUT "${VU_BINARY}"
        BYPRODUCTS "${VU_OBJECT}"
        COMMAND "${DVP_AS}" -32 -o "${VU_OBJECT}" "${VU_SOURCE}"
        COMMAND "${DVP_OBJCOPY}" -O binary -j .vutext "${VU_OBJECT}" "${VU_BINARY}"
        DEPENDS "${VU_SOURCE}" "${DVP_AS}" "${DVP_OBJCOPY}" VERBATIM)
    set(VU_BLOB "${CMAKE_CURRENT_BINARY_DIR}/${VU_GROUP}_blob.S")
    configure_file(micro_blob.S.in "${VU_BLOB}" @ONLY)
    set_source_files_properties("${VU_BLOB}" PROPERTIES OBJECT_DEPENDS "${VU_BINARY}")
    list(APPEND VU_SOURCES "${VU_GROUP}/main.cpp" "${VU_BLOB}")
endforeach()
add_executable(homebrew_vu0 ${VU_SOURCES})
set_target_properties(homebrew_vu0 PROPERTIES OUTPUT_NAME "homebrew-vu0"
    SUFFIX ".elf" CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(homebrew_vu0 PRIVATE -G0 -fno-pic -mno-abicalls
    "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-ffreestanding;-fno-exceptions;-fno-rtti;-fno-unwind-tables;-fno-asynchronous-unwind-tables>")
target_link_options(homebrew_vu0 PRIVATE -nostdlib -G0 -fno-pic -mno-abicalls
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/homebrew-vu0.map")
