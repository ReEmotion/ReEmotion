if(NOT LLVM_DIR)
    find_program(REEMOTION_LLVM_CONFIG NAMES llvm-config-21 llvm-config REQUIRED)
    execute_process(COMMAND "${REEMOTION_LLVM_CONFIG}" --cmakedir
        OUTPUT_VARIABLE LLVM_DIR OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
endif()
find_package(LLVM CONFIG REQUIRED)
if(NOT LLVM_ENABLE_THREADS)
    message(FATAL_ERROR "ReEmotion offline compilation requires LLVM thread support.")
endif()
if(NOT LLVM_VERSION_MAJOR EQUAL 21 OR NOT "X86" IN_LIST LLVM_TARGETS_TO_BUILD
   OR NOT "AArch64" IN_LIST LLVM_TARGETS_TO_BUILD)
    message(FATAL_ERROR "ReEmotion lowering requires LLVM 21.x with X86 and AArch64 targets.")
endif()
find_program(REEMOTION_BITCODE_CLANG NAMES clang clang-21
    HINTS "${LLVM_TOOLS_BINARY_DIR}" REQUIRED)
execute_process(COMMAND "${REEMOTION_BITCODE_CLANG}" --version
    RESULT_VARIABLE REEMOTION_BITCODE_CLANG_STATUS
    OUTPUT_VARIABLE REEMOTION_BITCODE_CLANG_VERSION)
if(NOT REEMOTION_BITCODE_CLANG_STATUS STREQUAL "0"
   OR NOT REEMOTION_BITCODE_CLANG_VERSION MATCHES "clang version 21\\.")
    message(FATAL_ERROR "EE stub generation requires Clang 21.x; set REEMOTION_BITCODE_CLANG to its path.")
endif()
separate_arguments(REEMOTION_LLVM_DEFINITIONS NATIVE_COMMAND "${LLVM_DEFINITIONS}")
if(TARGET LLVM)
    set(REEMOTION_LLVM_LIBRARIES LLVM)
else()
    llvm_map_components_to_libnames(REEMOTION_LLVM_LIBRARIES
        LTO Object Core BitReader BitWriter Linker IRReader AsmParser Analysis Passes IPO TransformUtils InstCombine ScalarOpts
        Target X86CodeGen X86Desc X86Info AArch64CodeGen AArch64Desc AArch64Info)
endif()
set(REEMOTION_EE_STUB_DIR "${PROJECT_BINARY_DIR}/generated/aot")
set(REEMOTION_EE_STUB_BC "${REEMOTION_EE_STUB_DIR}/ee_context_stub.bc")
set(REEMOTION_EE_STUB_HEADER "${REEMOTION_EE_STUB_BC}.h")
set(REEMOTION_PACKAGE_BC "${REEMOTION_EE_STUB_DIR}/package_memory.bc")

# Offline-only ADT users need Support's out-of-line allocation routines. Keep
# this dependency private so shared guest/runtime libraries remain LLVM-free.
add_library(reemotion_compiler_adt INTERFACE)
target_include_directories(reemotion_compiler_adt SYSTEM INTERFACE ${LLVM_INCLUDE_DIRS})
target_compile_options(reemotion_compiler_adt INTERFACE ${REEMOTION_LLVM_DEFINITIONS})
if(TARGET LLVM)
    target_link_libraries(reemotion_compiler_adt INTERFACE LLVM)
else()
    llvm_map_components_to_libnames(REEMOTION_ADT_LIBRARIES Support)
    target_link_libraries(reemotion_compiler_adt INTERFACE ${REEMOTION_ADT_LIBRARIES})
endif()
