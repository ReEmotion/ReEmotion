cmake_minimum_required(VERSION 3.25)

option(BOX2D_PS2_HOST_REFERENCE "Build the scalar host comparison program" OFF)
if(BOX2D_PS2_HOST_REFERENCE)
  if(NOT DEFINED CMAKE_C_COMPILER)
    set(CMAKE_C_COMPILER clang-21)
  endif()
  if(NOT DEFINED CMAKE_CXX_COMPILER)
    set(CMAKE_CXX_COMPILER clang++-21)
  endif()
endif()
project(Box2dPs2 LANGUAGES C CXX ASM)
if(BOX2D_PS2_HOST_REFERENCE)
  if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" OR
      NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "The host reference requires GNU-style Clang.")
  endif()
elseif(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
  message(FATAL_ERROR "Use $PS2DEV/share/ps2dev.cmake for the PS2 build.")
endif()

include(FetchContent)
set(BUILD_SHARED_LIBS OFF)
set(BOX2D_DISABLE_SIMD ON CACHE BOOL "Use the portable scalar solver" FORCE)
set(BOX2D_COMPILE_WARNING_AS_ERROR OFF CACHE BOOL "Upstream warning policy" FORCE)
FetchContent_Declare(box2d
  GIT_REPOSITORY https://github.com/erincatto/box2d.git
  GIT_TAG 8c661469c9507d3ad6fbd2fea3f1aa71669c2fe3)
FetchContent_MakeAvailable(box2d)
target_compile_options(box2d PRIVATE -ffp-contract=off -fno-fast-math)
target_compile_definitions(box2d PUBLIC B2_ENABLE_ASSERT)
install(FILES "${box2d_SOURCE_DIR}/LICENSE"
  DESTINATION share/licenses/box2d)

if(BOX2D_PS2_HOST_REFERENCE)
  add_executable(box2d_reference reference.cpp scene.cpp)
  target_link_libraries(box2d_reference PRIVATE box2d m)
  set(app box2d_reference)
else()
  # The upstream Generic-platform timer returns zero; use EE Count instead.
  get_target_property(box2d_sources box2d SOURCES)
  list(FILTER box2d_sources EXCLUDE REGEX "(^|/)timer\\.c$")
  set_property(TARGET box2d PROPERTY SOURCES "${box2d_sources}")
  target_sources(box2d PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/ps2_timer.c")
  target_link_libraries(box2d PUBLIC atomic)
  add_executable(box2d_ps2 main.cpp scene.cpp checkpoints.S
    ../common/serial_io.S)
  set_target_properties(box2d_ps2 PROPERTIES OUTPUT_NAME box2d-ps2 SUFFIX .elf)
  target_link_libraries(box2d_ps2 PRIVATE box2d)
  target_link_options(box2d_ps2 PRIVATE
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/box2d-ps2.map")
  install(TARGETS box2d_ps2 RUNTIME DESTINATION bin)
  set(app box2d_ps2)
endif()
set_target_properties(${app} PROPERTIES CXX_STANDARD 20
  CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(${app} PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-Werror;-fno-exceptions;-fno-rtti;-ffp-contract=off;-fno-fast-math>")
