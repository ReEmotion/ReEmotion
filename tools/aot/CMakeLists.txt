reemotion_add_tool(reemotion_aot reemotion-aot reemotion_ir_driver)
target_sources(reemotion_aot PRIVATE ir.cpp lower.cpp link.cpp)
target_link_libraries(reemotion_aot PRIVATE reemotion_lower_driver reemotion_link_driver reemotion_compiler_adt)

# A single linked executable; repair removed aliases on incremental builds too.
add_custom_target(reemotion_aot_aliases ALL
    COMMAND "${CMAKE_COMMAND}" -E create_symlink "$<TARGET_FILE_NAME:reemotion_aot>" "$<TARGET_FILE_DIR:reemotion_aot>/reemotion-ir"
    COMMAND "${CMAKE_COMMAND}" -E create_symlink "$<TARGET_FILE_NAME:reemotion_aot>" "$<TARGET_FILE_DIR:reemotion_aot>/reemotion-lower"
    COMMAND "${CMAKE_COMMAND}" -E create_symlink "$<TARGET_FILE_NAME:reemotion_aot>" "$<TARGET_FILE_DIR:reemotion_aot>/reemotion-link"
    DEPENDS reemotion_aot
    VERBATIM)
