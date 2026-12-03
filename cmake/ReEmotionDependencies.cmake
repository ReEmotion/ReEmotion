include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
find_package(Threads REQUIRED)

set(SPDLOG_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_EXAMPLE_HO OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS_HO OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)
set(SPDLOG_NO_EXCEPTIONS ON CACHE BOOL "" FORCE)
set(SPDLOG_USE_STD_FORMAT OFF CACHE BOOL "" FORCE)
set(SPDLOG_FMT_EXTERNAL OFF CACHE BOOL "" FORCE)
set(SPDLOG_FMT_EXTERNAL_HO OFF CACHE BOOL "" FORCE)
FetchContent_Declare(spdlog
    URL https://codeload.github.com/gabime/spdlog/tar.gz/refs/tags/v1.17.0
    URL_HASH SHA256=d8862955c6d74e5846b3f580b1605d2428b11d97a410d86e2fb13e857cd3a744
)
function(reemotion_fetch_spdlog)
    # Do not let a parent's BUILD_SHARED_LIBS select a shared logging dependency.
    set(BUILD_SHARED_LIBS OFF)
    FetchContent_MakeAvailable(spdlog)
endfunction()
reemotion_fetch_spdlog()
target_compile_options(spdlog PRIVATE -fno-rtti)

set(CRC32C_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CRC32C_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(CRC32C_USE_GLOG OFF CACHE BOOL "" FORCE)
set(CRC32C_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(crc32c
    URL https://codeload.github.com/google/crc32c/tar.gz/02e65f4fd3065d27b2e29324800ca6d04df16126
    URL_HASH SHA256=50ac512ad20ebca0be21bcf7c3c6d15aa3fcc27550b09825fab061bffe512bdf
)
FetchContent_MakeAvailable(crc32c)

# Build our own host SDL2, independently of both system SDL and the PS2DEV
# guest SDL port. Keep the usual FetchContent local-source override available.
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_STATIC_PIC ON CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL2_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
set(SDL2_DISABLE_SDL2MAIN ON CACHE BOOL "" FORCE)
FetchContent_Declare(sdl2
    URL https://codeload.github.com/libsdl-org/SDL/tar.gz/refs/tags/release-2.32.10
    URL_HASH SHA256=03f9d7c191a837525c9cda6406af2f2e48be02b5e7eb03d949cc9f1e9ca41c8b
)
FetchContent_MakeAvailable(sdl2)
if(REEMOTION_ENABLE_TSAN)
    # Instrument our static SDL too: the targeted tests exercise both owners.
    target_compile_options(SDL2-static PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
endif()

# ETL stays private to bounded host containers; keep upstream CTest disabled.
FetchContent_Declare(etl
    URL https://codeload.github.com/ETLCPP/etl/tar.gz/refs/tags/20.49.0
    URL_HASH SHA256=b3e7a5544795ec8f4a1b2ab46f6e88fdb78be5a07738f008ce11dd37ed14b6e4
)
function(reemotion_fetch_etl)
    set(BUILD_TESTS OFF)
    FetchContent_MakeAvailable(etl)
endfunction()
reemotion_fetch_etl()
add_library(reemotion_fixed_containers INTERFACE)
target_link_libraries(reemotion_fixed_containers INTERFACE etl::etl reemotion_options)
