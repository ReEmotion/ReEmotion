cmake_minimum_required(VERSION 3.20)

project(ReEmotionGs LANGUAGES CXX ASM)

if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR
        "Configure this standalone homebrew with $PS2DEV/share/ps2dev.cmake."
    )
endif()

function(add_gs_program target name)
    add_executable(${target} main.cpp startup.S)
    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME "${name}"
        SUFFIX ".elf"
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(${target} PRIVATE
        -G0 -fno-pic -mno-abicalls
        "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-ffreestanding;-fno-exceptions;-fno-rtti;-fno-unwind-tables;-fno-asynchronous-unwind-tables>"
    )
    # Keep the PS2DEV linker script, but replace its normal CRT/library startup.
    target_link_options(${target} PRIVATE
        -nostdlib -G0 -fno-pic -mno-abicalls
        "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/${name}.map"
    )
    # Aggregate initialization needs the real SDK memset, with the existing custom
    # entry/exit retained. Do not provide a test replacement for guest libc code.
    target_link_libraries(${target} PRIVATE kernel)
endfunction()

# Keep the complete ELF for Play!/PCSX2/manual comparison.
add_gs_program(homebrew_gs homebrew-gs)
# The grouped variant consumes explicit SetupThread launch arguments. Compile
# its code once; each test process starts a fresh instance of the same package.
add_gs_program(homebrew_gs_groups homebrew-gs-groups)
target_compile_definitions(homebrew_gs_groups PRIVATE REEMOTION_GS_CASE_GROUPS=1)

# A controlled IPU group in this existing fixture; no extra executable/entry.
if(REEMOTION_IPU_FIXTURE)
    target_compile_definitions(homebrew_gs PRIVATE REEMOTION_IPU_FIXTURE=1)
endif()
