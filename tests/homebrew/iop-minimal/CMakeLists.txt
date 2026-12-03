cmake_minimum_required(VERSION 3.20)
project(iop_minimal NONE)
find_program(IOP_AS mipsel-none-elf-as HINTS "$ENV{PS2DEV}/iop/bin" REQUIRED)
find_program(IOP_LD mipsel-none-elf-ld HINTS "$ENV{PS2DEV}/iop/bin" REQUIRED)
find_program(IOP_FIXUP ps2-irxgen HINTS "$ENV{PS2SDK}/bin" REQUIRED)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/minimal.irx"
    COMMAND "${IOP_AS}" -march=r3000 -o minimal.o "${CMAKE_CURRENT_SOURCE_DIR}/minimal.S"
    COMMAND "${IOP_LD}" --emit-relocs -T "${CMAKE_CURRENT_SOURCE_DIR}/minimal.ld" -o minimal.elf minimal.o
    # irxgen may report failure without a failing exit status. Require a fresh
    # temporary output before publishing it as the fixture.
    COMMAND "${CMAKE_COMMAND}" -E rm -f minimal.next.irx
    COMMAND "${IOP_FIXUP}" minimal.elf minimal.next.irx
    COMMAND "${CMAKE_COMMAND}" -E rename minimal.next.irx minimal.irx
    DEPENDS minimal.S minimal.ld VERBATIM)
add_custom_target(iop_minimal ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/minimal.irx")
