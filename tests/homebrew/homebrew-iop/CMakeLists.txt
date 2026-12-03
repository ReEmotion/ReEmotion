cmake_minimum_required(VERSION 3.20)
project(ReEmotionIopSuite NONE)
option(REEMOTION_KERNEL_CYCLES "Measure original EE/IOP BIOS services in this existing homebrew" OFF)
find_program(IOP_AS mipsel-none-elf-as HINTS "$ENV{PS2DEV}/iop/bin" REQUIRED)
find_program(IOP_LD mipsel-none-elf-ld HINTS "$ENV{PS2DEV}/iop/bin" REQUIRED)
find_program(IOP_FIXUP ps2-irxgen HINTS "$ENV{PS2SDK}/bin" REQUIRED)
find_program(IOP_CC mipsel-none-elf-gcc HINTS "$ENV{PS2DEV}/iop/bin" REQUIRED)
foreach(name IN ITEMS server lifecycle mmio library client cdvd)
  if(REEMOTION_KERNEL_CYCLES AND name STREQUAL "server")
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/server.irx"
      COMMAND "${IOP_AS}" -march=r3000 -msoft-float --defsym REEMOTION_KERNEL_CYCLES=1 -o server.o "${CMAKE_CURRENT_SOURCE_DIR}/server.S"
      COMMAND "${IOP_AS}" -march=r3000 -msoft-float -o kernel-cycles-iop-asm.o "${CMAKE_CURRENT_SOURCE_DIR}/kernel-cycles-iop.S"
      COMMAND "${IOP_CC}" -I "$ENV{PS2SDK}/iop/include" -I "$ENV{PS2SDK}/common/include"
        -D_IOP -march=r3000 -msoft-float -mno-explicit-relocs -G0 -mno-abicalls -fno-pic
        -ffreestanding -fno-builtin -fno-jump-tables -O2 -c
        "${CMAKE_CURRENT_SOURCE_DIR}/kernel-cycles-iop.c" -o kernel-cycles-iop-c.o
      COMMAND "${IOP_LD}" --emit-relocs -T "${CMAKE_CURRENT_SOURCE_DIR}/../homebrew-pss/pcm.ld"
        -o server.elf server.o kernel-cycles-iop-asm.o kernel-cycles-iop-c.o
      COMMAND "${CMAKE_COMMAND}" -E rm -f server.next.irx
      COMMAND "${IOP_FIXUP}" server.elf server.next.irx
      COMMAND "${CMAKE_COMMAND}" -E rename server.next.irx server.irx
      DEPENDS server.S kernel-cycles-iop.S kernel-cycles-iop.c kernel-cycles.h ../homebrew-pss/pcm.ld VERBATIM)
  else()
  add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${name}.irx"
    COMMAND "${IOP_AS}" -march=r3000 -o "${name}.o" "${CMAKE_CURRENT_SOURCE_DIR}/${name}.S"
    COMMAND "${IOP_LD}" --emit-relocs -T "${CMAKE_CURRENT_SOURCE_DIR}/../iop-minimal/minimal.ld" -o "${name}.elf" "${name}.o"
    COMMAND "${CMAKE_COMMAND}" -E rm -f "${name}.next.irx"
    COMMAND "${IOP_FIXUP}" "${name}.elf" "${name}.next.irx"
    COMMAND "${CMAKE_COMMAND}" -E rename "${name}.next.irx" "${name}.irx"
    DEPENDS "${name}.S" ../iop-minimal/minimal.ld VERBATIM)
  endif()
  list(APPEND outputs "${CMAKE_CURRENT_BINARY_DIR}/${name}.irx")
endforeach()
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/kernel.irx"
  COMMAND "${IOP_CC}" -I "$ENV{PS2SDK}/iop/include" -I "$ENV{PS2SDK}/common/include"
    -D_IOP -march=r3000 -msoft-float -mno-explicit-relocs -G0 -mno-abicalls -fno-pic -ffreestanding
    -fno-builtin -O2 -nostdlib -Wl,--emit-relocs -Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/../iop-minimal/minimal.ld
    "${CMAKE_CURRENT_SOURCE_DIR}/kernel.c" "${CMAKE_CURRENT_SOURCE_DIR}/kernel-imports.S" -o kernel.elf
  COMMAND "${IOP_FIXUP}" kernel.elf kernel.next.irx
  COMMAND "${CMAKE_COMMAND}" -E rename kernel.next.irx kernel.irx
  DEPENDS kernel.c kernel-imports.S ../iop-minimal/minimal.ld VERBATIM)
list(APPEND outputs "${CMAKE_CURRENT_BINARY_DIR}/kernel.irx")
add_custom_target(homebrew_iop ALL DEPENDS ${outputs})
if(PS2)
  enable_language(C ASM)
  configure_file(module_blob.S.in module_blob.S @ONLY)
  set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/module_blob.S"
    PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/server.irx")
  add_executable(homebrew_iop_ee main.c "${CMAKE_CURRENT_BINARY_DIR}/module_blob.S" ../common/serial_io.S)
  if(REEMOTION_KERNEL_CYCLES)
    target_sources(homebrew_iop_ee PRIVATE kernel-cycles-ee.c kernel-cycles-ee.S)
    target_compile_definitions(homebrew_iop_ee PRIVATE REEMOTION_KERNEL_CYCLES=1)
  endif()
  add_dependencies(homebrew_iop_ee homebrew_iop)
  set_target_properties(homebrew_iop_ee PROPERTIES OUTPUT_NAME homebrew-iop SUFFIX .elf C_STANDARD 11)
  target_compile_options(homebrew_iop_ee PRIVATE -G0 -fno-pic -mno-abicalls
      "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-ffreestanding;-fno-builtin>")
  target_link_libraries(homebrew_iop_ee PRIVATE c kernel)
  target_link_options(homebrew_iop_ee PRIVATE "-Wl,-u,memset" "-Wl,-u,strlen"
      "-Wl,-u,memcpy" "-Wl,-u,strncpy"
      "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/homebrew-iop.map")
endif()
