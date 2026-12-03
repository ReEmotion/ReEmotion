cmake_minimum_required(VERSION 3.20)
project(ReEmotionPssDiagnostic LANGUAGES C ASM)
if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR "Use the installed PS2DEV toolchain.")
endif()
set(PSS_MEDIA_DIR "" CACHE PATH "Synthetic media produced by validate_serial_homebrew.py --pss-generate")
foreach(name movie.pss media_config.h pss-libsd.irx)
    if(NOT EXISTS "${PSS_MEDIA_DIR}/${name}")
        message(FATAL_ERROR "Missing ${name}; generate controlled media first.")
    endif()
endforeach()
foreach(name pss-libsd.irx)
    configure_file("${PSS_MEDIA_DIR}/${name}" "${CMAKE_CURRENT_BINARY_DIR}/${name}" COPYONLY)
endforeach()
find_program(IOP_CC mipsel-none-elf-gcc HINTS "$ENV{PS2DEV}/iop/bin" REQUIRED)
find_program(IOP_FIXUP ps2-irxgen HINTS "$ENV{PS2SDK}/bin" REQUIRED)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/pss-pcm.irx"
    COMMAND "${IOP_CC}" -I "$ENV{PS2SDK}/iop/include" -I "$ENV{PS2SDK}/common/include"
        -D_IOP -march=r3000 -msoft-float -mno-explicit-relocs -G0 -mno-abicalls -fno-pic
        -ffreestanding -fno-builtin -O2 -nostdlib -Wl,--emit-relocs
        -Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/pcm.ld
        "${CMAKE_CURRENT_SOURCE_DIR}/pcm.c" "${CMAKE_CURRENT_SOURCE_DIR}/pcm-imports.S" -o pss-pcm.elf
    COMMAND "${IOP_FIXUP}" pss-pcm.elf pss-pcm.next.irx
    COMMAND "${CMAKE_COMMAND}" -E rename pss-pcm.next.irx pss-pcm.irx
    DEPENDS pcm.c pcm-imports.S pcm.ld VERBATIM)
add_custom_target(pss_pcm ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/pss-pcm.irx")
configure_file(media.S.in media.S @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/media.S" PROPERTIES
    OBJECT_DEPENDS "${PSS_MEDIA_DIR}/movie.pss")
add_executable(homebrew_pss main.c markers.S "${CMAKE_CURRENT_BINARY_DIR}/media.S" ../common/serial_io.S)
target_include_directories(homebrew_pss PRIVATE "${PSS_MEDIA_DIR}")
set_target_properties(homebrew_pss PROPERTIES OUTPUT_NAME homebrew-pss SUFFIX .elf
    C_STANDARD 11 C_STANDARD_REQUIRED ON)
# Keep all phase marker arrivals visible to offline control-flow discovery.
target_compile_options(homebrew_pss PRIVATE -G0 -fno-pic -mno-abicalls
    "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-ffreestanding;-fno-builtin;-fno-jump-tables>")
# Real installed SDK MPEG and guest kernel implementations.
target_link_libraries(homebrew_pss PRIVATE mpeg c kernel)
target_link_options(homebrew_pss PRIVATE "-Wl,-u,memset" "-Wl,-u,memcpy"
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/homebrew-pss.map")
