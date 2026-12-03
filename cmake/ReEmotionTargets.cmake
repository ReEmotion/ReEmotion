# Keep target policy shared; components own their source lists and dependencies.
function(reemotion_add_library target)
    add_library(${target} STATIC ${ARGN})
    target_link_libraries(${target} PUBLIC reemotion_options reemotion_sanitizers)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endfunction()

function(reemotion_add_tool target output_name library)
    add_executable(${target} main.cpp)
    set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output_name}"
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
    target_link_libraries(${target} PRIVATE ${library})
    if(NOT target STREQUAL "reemotion_stub_prepare")
        target_link_libraries(${target} PRIVATE reemotion_cli_logging)
    endif()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endfunction()
