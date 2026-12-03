reemotion_add_library(reemotion_coroutine coroutine/scheduler.cpp)
target_link_libraries(reemotion_coroutine PRIVATE Threads::Threads)

reemotion_add_library(reemotion_crash crash.cpp)
target_link_libraries(reemotion_crash PRIVATE Threads::Threads)

reemotion_add_library(reemotion_support file_io.cpp profiling.cpp binary_profiling.cpp profiling_trace.cpp memory_hash.cpp ee_code_capture.cpp)
target_link_libraries(reemotion_support PUBLIC reemotion_profiling_config)
target_link_libraries(reemotion_support PRIVATE reemotion_lz4)
# Keep optional CPU instructions confined to the checked hash implementation.
# Do not require the rest of Runtime or generated guest code to enable crypto.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    target_sources(reemotion_support PRIVATE memory_hash_gxhash.cpp)
    set_source_files_properties(memory_hash_gxhash.cpp PROPERTIES COMPILE_OPTIONS "-maes;-msse2")
    target_compile_definitions(reemotion_support PRIVATE REEMOTION_HAS_GXHASH=1)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    target_sources(reemotion_support PRIVATE memory_hash_gxhash.cpp)
    set_source_files_properties(memory_hash_gxhash.cpp PROPERTIES COMPILE_OPTIONS "-march=armv8-a+crypto")
    target_compile_definitions(reemotion_support PRIVATE REEMOTION_HAS_GXHASH=1)
endif()
target_include_directories(reemotion_support SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/third_party/gxhash")

reemotion_add_library(reemotion_logging logger.cpp)
target_link_libraries(reemotion_logging PUBLIC spdlog::spdlog PRIVATE reemotion_crash)
