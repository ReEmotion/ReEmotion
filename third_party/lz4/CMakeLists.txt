add_library(reemotion_lz4 STATIC lz4.c)
target_include_directories(reemotion_lz4 SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(reemotion_lz4 PROPERTIES POSITION_INDEPENDENT_CODE ON)
