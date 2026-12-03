add_library(reemotion_play_spu2 STATIC Iop_SpuBase.cpp Iop_Spu2.cpp Iop_Spu2_Core.cpp)
target_include_directories(reemotion_play_spu2 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(reemotion_play_spu2 PRIVATE cxx_std_20)
target_compile_options(reemotion_play_spu2 PRIVATE -fno-exceptions -fno-rtti -fno-strict-aliasing)
