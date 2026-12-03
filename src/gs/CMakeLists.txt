include(FetchContent)
set(VULKAN_HEADERS_ENABLE_MODULE OFF CACHE BOOL "" FORCE)
set(VULKAN_HEADERS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(VULKAN_HEADERS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(vulkan_headers
  URL https://codeload.github.com/KhronosGroup/Vulkan-Headers/tar.gz/refs/tags/v1.3.290
  URL_HASH SHA256=f38a653bf93cab7a2a229a53d2d53b1cba9a2819e4c0a7de13c54085bde9bcf5)
FetchContent_MakeAvailable(vulkan_headers)
find_program(REEMOTION_GLSLANG NAMES glslangValidator glslang HINTS "${PROJECT_SOURCE_DIR}/../RK3566-Rocknix/gs-bench/host-tools/root/usr/bin" REQUIRED)
find_program(REEMOTION_SPIRV_VAL NAMES spirv-val HINTS "${PROJECT_SOURCE_DIR}/../RK3566-Rocknix/gs-bench/host-tools/root/usr/bin" REQUIRED)
set(gs_shaders)
foreach(shader draw.vert draw.frag draw.interlock.frag scan.vert scan.frag memory.comp raster.comp)
  set(source "${shader}")
  set(shader_defines)
  if(shader STREQUAL "draw.interlock.frag")
    set(source draw.frag)
    set(shader_defines -DREEMOTION_GS_INTERLOCK=1)
  endif()
  string(REPLACE "." "_" symbol "${shader}")
  set(output "${PROJECT_BINARY_DIR}/generated/gs/${shader}.h")
  add_custom_command(OUTPUT "${output}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${PROJECT_BINARY_DIR}/generated/gs"
    COMMAND "${REEMOTION_GLSLANG}" -V --target-env vulkan1.1 ${shader_defines} "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source}" -o "${output}.spv"
    COMMAND "${REEMOTION_SPIRV_VAL}" --target-env vulkan1.1 "${output}.spv"
    COMMAND "${REEMOTION_XXD}" -i -n "reemotion_gs_${symbol}" "${output}.spv" "${output}"
    DEPENDS "shaders/${source}" shaders/memory.glsl shaders/pixel.glsl shaders/source.glsl VERBATIM)
  list(APPEND gs_shaders "${output}")
endforeach()
reemotion_add_library(reemotion_gs core.cpp transport.cpp)
target_link_libraries(reemotion_gs PRIVATE Threads::Threads reemotion_support)
reemotion_add_library(reemotion_gs_vulkan vulkan.cpp vulkan_config.cpp ${gs_shaders})
target_include_directories(reemotion_gs_vulkan PRIVATE "${PROJECT_BINARY_DIR}/generated/gs")
target_link_libraries(reemotion_gs_vulkan PUBLIC reemotion_gs PRIVATE Vulkan::Headers SDL2::SDL2-static reemotion_logging reemotion_support reemotion_profiling_config)
