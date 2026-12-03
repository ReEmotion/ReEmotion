cmake_minimum_required(VERSION 3.20)
project(HelloReEmotionSifRpc LANGUAGES C ASM)
if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR "Use the independent PS2DEV CMake toolchain.")
endif()
add_executable(hello_reemotion_sif_rpc main.c ../common/serial_io.S)
set_target_properties(hello_reemotion_sif_rpc PROPERTIES
    OUTPUT_NAME hello-reemotion-sif-rpc SUFFIX .elf
    C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_compile_options(hello_reemotion_sif_rpc PRIVATE -G0 -fno-pic -mno-abicalls
    "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-ffreestanding;-fno-builtin>")
target_link_libraries(hello_reemotion_sif_rpc PRIVATE c kernel)
# Match SDL's newlib string helpers instead of kernel's extra MMI variants.
target_link_options(hello_reemotion_sif_rpc PRIVATE "-Wl,-u,memset"
    "-Wl,-u,strlen"
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/hello-reemotion-sif-rpc.map")
