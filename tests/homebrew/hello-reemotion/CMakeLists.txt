cmake_minimum_required(VERSION 3.20)

project(HelloReEmotion LANGUAGES CXX)

if(NOT PS2 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "mips")
    message(FATAL_ERROR
        "Configure this standalone homebrew with $PS2DEV/share/ps2dev.cmake."
    )
endif()

find_package(SDL2 CONFIG REQUIRED COMPONENTS SDL2-static SDL2main SDL2test)

add_executable(hello_reemotion main.cpp)
set_target_properties(hello_reemotion PROPERTIES
    OUTPUT_NAME "hello-reemotion"
    SUFFIX ".elf"
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_compile_options(hello_reemotion PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(hello_reemotion PRIVATE
    SDL2::SDL2main
    SDL2::SDL2test
    SDL2::SDL2-static
)
target_link_options(hello_reemotion PRIVATE
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/hello-reemotion.map"
)
