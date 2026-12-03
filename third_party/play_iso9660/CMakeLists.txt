# The upstream parser uses exceptions internally. This private library catches
# them at the Result-based IsoImage boundary; they never reach Runtime callers.
add_library(reemotion_iso_image STATIC
    iso9660/ISO9660.cpp iso9660/DirectoryRecord.cpp iso9660/PathTable.cpp
    iso9660/PathTableRecord.cpp iso9660/VolumeDescriptor.cpp iso9660/File.cpp
    framework/Stream.cpp ../../src/support/iso_image.cpp)
target_include_directories(reemotion_iso_image PUBLIC "${PROJECT_SOURCE_DIR}/include"
    PRIVATE iso9660 framework)
target_compile_features(reemotion_iso_image PUBLIC cxx_std_20)
target_compile_options(reemotion_iso_image PRIVATE -fexceptions -fno-rtti)
target_link_libraries(reemotion_iso_image PRIVATE reemotion_sanitizers)
