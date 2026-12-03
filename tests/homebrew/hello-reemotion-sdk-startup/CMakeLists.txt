cmake_minimum_required(VERSION 3.20)
project(HelloReEmotionSdkStartup LANGUAGES C ASM)
if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR "Use the independent PS2DEV CMake toolchain.")
endif()
add_executable(hello_reemotion_sdk_startup main.c ../common/serial_io.S)
set_target_properties(hello_reemotion_sdk_startup PROPERTIES
    OUTPUT_NAME hello-reemotion-sdk-startup SUFFIX .elf
    C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_compile_options(hello_reemotion_sdk_startup PRIVATE -G0 -fno-pic -mno-abicalls
    "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-ffreestanding;-fno-builtin>")
# Resolve memset from the actual SDK kernel archive, including its MMI path.
target_link_libraries(hello_reemotion_sdk_startup PRIVATE kernel c)
target_link_options(hello_reemotion_sdk_startup PRIVATE
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/hello-reemotion-sdk-startup.map")
