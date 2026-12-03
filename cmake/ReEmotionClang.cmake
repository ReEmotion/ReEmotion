# Select Clang for a fresh host build while respecting explicit compiler choices
# and toolchain files. Unsupported choices are rejected after identification.
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL "")
    if(NOT DEFINED CMAKE_C_COMPILER AND "$ENV{CC}" STREQUAL "")
        find_program(REEMOTION_CLANG NAMES clang-21 clang REQUIRED)
        set(CMAKE_C_COMPILER "${REEMOTION_CLANG}" CACHE FILEPATH "C compiler")
    endif()
    if(NOT DEFINED CMAKE_CXX_COMPILER AND "$ENV{CXX}" STREQUAL "")
        find_program(REEMOTION_CLANGXX NAMES clang++-21 clang++ REQUIRED)
        set(CMAKE_CXX_COMPILER "${REEMOTION_CLANGXX}" CACHE FILEPATH "C++ compiler")
    endif()
endif()

