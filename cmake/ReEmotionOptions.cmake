foreach(language IN ITEMS C CXX)
    if(NOT CMAKE_${language}_COMPILER_ID MATCHES "^(Apple)?Clang$"
       OR CMAKE_${language}_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        message(FATAL_ERROR
            "ReEmotion requires Clang with the GNU-style driver for host C and C++. "
            "Selected ${language} compiler: ${CMAKE_${language}_COMPILER} "
            "(${CMAKE_${language}_COMPILER_ID}). "
            "Configure a fresh build with -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++.")
    endif()
endforeach()

find_program(REEMOTION_XXD NAMES xxd REQUIRED)
execute_process(COMMAND "${REEMOTION_XXD}" -v
    RESULT_VARIABLE REEMOTION_XXD_STATUS
    OUTPUT_VARIABLE REEMOTION_XXD_STDOUT
    ERROR_VARIABLE REEMOTION_XXD_STDERR)
if(NOT REEMOTION_XXD_STATUS STREQUAL "0"
   OR NOT "${REEMOTION_XXD_STDOUT}${REEMOTION_XXD_STDERR}" MATCHES "^xxd ")
    message(FATAL_ERROR
        "ReEmotion requires a working xxd executable. Install xxd and configure again, "
        "or set REEMOTION_XXD to its absolute path.")
endif()
message(STATUS "Found xxd: ${REEMOTION_XXD}")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)


add_library(reemotion_options INTERFACE)
target_include_directories(reemotion_options INTERFACE "${PROJECT_SOURCE_DIR}/include")
target_compile_features(reemotion_options INTERFACE cxx_std_20)
target_compile_options(reemotion_options INTERFACE -fno-exceptions -fno-rtti)

option(REEMOTION_ENABLE_PROFILING "Collect binary timestamp traces and module profiling counters" OFF)
add_library(reemotion_profiling_config INTERFACE)
target_compile_definitions(reemotion_profiling_config INTERFACE
    REEMOTION_ENABLE_PROFILING=$<BOOL:${REEMOTION_ENABLE_PROFILING}>)

option(REEMOTION_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer for host targets" OFF)

option(REEMOTION_ENABLE_TSAN "Enable ThreadSanitizer for host targets" OFF)
if(REEMOTION_ENABLE_TSAN AND REEMOTION_ENABLE_SANITIZERS)
    message(FATAL_ERROR "ThreadSanitizer cannot be combined with AddressSanitizer/UndefinedBehaviorSanitizer.")
endif()

add_library(reemotion_sanitizers INTERFACE)
if(REEMOTION_ENABLE_SANITIZERS)
    target_compile_options(reemotion_sanitizers INTERFACE
        -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(reemotion_sanitizers INTERFACE -fsanitize=address,undefined)
endif()


if(REEMOTION_ENABLE_TSAN)
    target_compile_options(reemotion_sanitizers INTERFACE
        -fsanitize=thread -fno-omit-frame-pointer)
    target_link_options(reemotion_sanitizers INTERFACE -fsanitize=thread)
endif()
