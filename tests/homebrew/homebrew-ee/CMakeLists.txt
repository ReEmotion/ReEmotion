cmake_minimum_required(VERSION 3.20)
project(HomebrewReEmotionEe LANGUAGES C CXX ASM)
if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR "Configure this standalone homebrew with the PS2DEV toolchain.")
endif()
add_library(ee_probes OBJECT mmi.S)
add_library(ee_overlay_sources OBJECT overlay_sources.S)
target_compile_options(ee_overlay_sources PRIVATE -G0 -fno-pic -mno-abicalls)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/overlay-v1.bin" "${CMAKE_CURRENT_BINARY_DIR}/overlay-v2.bin"
    COMMAND "${CMAKE_OBJCOPY}" -O binary -j .rodata.overlay_v1 "$<TARGET_OBJECTS:ee_overlay_sources>" "${CMAKE_CURRENT_BINARY_DIR}/overlay-v1.bin"
    COMMAND "${CMAKE_OBJCOPY}" -O binary -j .rodata.overlay_v2 "$<TARGET_OBJECTS:ee_overlay_sources>" "${CMAKE_CURRENT_BINARY_DIR}/overlay-v2.bin"
    DEPENDS ee_overlay_sources VERBATIM)
add_custom_target(ee_overlay_bytes ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/overlay-v1.bin" "${CMAKE_CURRENT_BINARY_DIR}/overlay-v2.bin")
target_compile_options(ee_probes PRIVATE -G0 -fno-pic -mno-abicalls)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/probes-object.txt" CONTENT "$<JOIN:$<TARGET_OBJECTS:ee_probes>,\n>\n")
find_program(DVP_AS NAMES dvp-as HINTS "$ENV{PS2DEV}/dvp/bin" REQUIRED)
find_program(DVP_OBJCOPY NAMES dvp-objcopy HINTS "$ENV{PS2DEV}/dvp/bin" REQUIRED)
set(VU1_BINARY "${CMAKE_CURRENT_BINARY_DIR}/vu1.bin")
add_custom_command(OUTPUT "${VU1_BINARY}"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/vu1.o"
    COMMAND "${DVP_AS}" -32 -o "${CMAKE_CURRENT_BINARY_DIR}/vu1.o" "${CMAKE_CURRENT_SOURCE_DIR}/vu1.vsm"
    COMMAND "${DVP_OBJCOPY}" -O binary -j .vutext "${CMAKE_CURRENT_BINARY_DIR}/vu1.o" "${VU1_BINARY}"
    DEPENDS vu1.vsm "${DVP_AS}" "${DVP_OBJCOPY}" VERBATIM)
configure_file(vu1_blob.S.in "${CMAKE_CURRENT_BINARY_DIR}/vu1_blob.S" @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/vu1_blob.S" PROPERTIES OBJECT_DEPENDS "${VU1_BINARY}")
add_executable(homebrew_ee scalar.c scalar.S vif.c overlay.c overlay_entry.S "${CMAKE_CURRENT_BINARY_DIR}/vu1_blob.S" $<TARGET_OBJECTS:ee_probes> $<TARGET_OBJECTS:ee_overlay_sources> ../common/serial_io.S ../hello-reemotion-serial/startup.S)
set_target_properties(homebrew_ee PROPERTIES OUTPUT_NAME "homebrew-ee" SUFFIX ".elf")
target_compile_options(homebrew_ee PRIVATE -G0 -fno-pic -mno-abicalls "$<$<COMPILE_LANGUAGE:C>:-ffreestanding;-fno-builtin;-Wall;-Wextra>")
target_link_options(homebrew_ee PRIVATE -nostdlib -G0 -fno-pic -mno-abicalls)
