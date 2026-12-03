add_custom_command(OUTPUT "${REEMOTION_EE_STUB_BC}" "${REEMOTION_EE_STUB_HEADER}"
    BYPRODUCTS "${REEMOTION_EE_STUB_DIR}/ee_context_stub.seed.bc"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${REEMOTION_EE_STUB_DIR}"
    COMMAND "${REEMOTION_BITCODE_CLANG}" --target=x86_64-unknown-linux-gnu
        -std=c11 -ffreestanding -fPIC -O0 -ffp-model=strict -ffp-contract=off -fno-math-errno
        -Xclang -disable-O0-optnone -fno-stack-protector -fno-discard-value-names -g0
        -fno-unwind-tables -fno-asynchronous-unwind-tables
        -I "${PROJECT_SOURCE_DIR}/include"
        -emit-llvm -c "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_context_stub.c"
        -o "${REEMOTION_EE_STUB_DIR}/ee_context_stub.seed.bc"
    COMMAND $<TARGET_FILE:reemotion_stub_prepare>
        "${REEMOTION_EE_STUB_DIR}/ee_context_stub.seed.bc" "${REEMOTION_EE_STUB_BC}"
    COMMAND "${REEMOTION_XXD}" -i -n reemotion_ee_stub_bitcode
        "${REEMOTION_EE_STUB_BC}" "${REEMOTION_EE_STUB_HEADER}"
    DEPENDS "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/abi_constants.h"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/vu_simd.h"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_access.h"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/iop_stub.c"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/iop_execution.h"
        "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/iop_abi.h"
        "${PROJECT_SOURCE_DIR}/include/reemotion/ps2/iop_cycles.h"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/static_mapping.h"
        "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/mapping_abi.h"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/cop0_stub.c"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/cop0_semantics.h"
        "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/cop0_state.h"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_integer.c"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_integer.h"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_mmi.h"
        "${PROJECT_SOURCE_DIR}/include/reemotion/ps2/ee_mmi.def"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_merge.c"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_execution.c"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_code_pages.h"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_bitstream.c"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_execution.h"
        "${PROJECT_SOURCE_DIR}/src/aot/stub/fp_stub.c"
    DEPENDS "${PROJECT_SOURCE_DIR}/src/aot/stub/syscall_specialized.c" "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/hle_services.def"
    DEPENDS reemotion_stub_prepare "${PROJECT_SOURCE_DIR}/src/aot/stub/cop1_stub.c" "${PROJECT_SOURCE_DIR}/src/aot/stub/cop1_stub.h" "${PROJECT_SOURCE_DIR}/src/aot/stub/cop1_numeric.h" "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_context_stub.c" "${PROJECT_SOURCE_DIR}/src/aot/stub/ee_context_stub.h" "${PROJECT_SOURCE_DIR}/src/aot/stub/vu_stub.c" "${PROJECT_SOURCE_DIR}/src/aot/stub/vu_semantics.h" "${PROJECT_SOURCE_DIR}/src/ps2/vu_control.h" "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/vu_state.h" "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/vu0_abi.h" "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/memory_abi.h" "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/fixed_address.h" "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/ee_context.h" "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/hle_abi.h" "${PROJECT_SOURCE_DIR}/include/reemotion/runtime/machine_abi.h" "${REEMOTION_BITCODE_CLANG}" "${REEMOTION_XXD}"
    COMMENT "Prepare and embed the shared unoptimized EE context bitcode template"
    VERBATIM)
add_custom_command(OUTPUT "${REEMOTION_PACKAGE_BC}" "${REEMOTION_PACKAGE_BC}.h"
    BYPRODUCTS "${REEMOTION_EE_STUB_DIR}/package_memory.seed.bc"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${REEMOTION_EE_STUB_DIR}"
    COMMAND "${REEMOTION_BITCODE_CLANG}" --target=x86_64-unknown-linux-gnu
        -std=c11 -ffreestanding -fno-builtin -fPIC -O0
        -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -g0
        -emit-llvm -c "${PROJECT_SOURCE_DIR}/src/aot/stub/package_memory.c" -o "${REEMOTION_EE_STUB_DIR}/package_memory.seed.bc"
    COMMAND $<TARGET_FILE:reemotion_stub_prepare>
        "${REEMOTION_EE_STUB_DIR}/package_memory.seed.bc" "${REEMOTION_PACKAGE_BC}"
    COMMAND "${REEMOTION_XXD}" -i -n reemotion_package_memory
        "${REEMOTION_PACKAGE_BC}" "${REEMOTION_PACKAGE_BC}.h"
    DEPENDS reemotion_stub_prepare "${PROJECT_SOURCE_DIR}/src/aot/stub/package_memory.c" "${REEMOTION_BITCODE_CLANG}" "${REEMOTION_XXD}"
    VERBATIM)

# Consumers are in another directory: attach output rules to a real dependency target.
add_custom_target(reemotion_stub_bitcode
    DEPENDS "${REEMOTION_EE_STUB_BC}" "${REEMOTION_EE_STUB_HEADER}"
            "${REEMOTION_PACKAGE_BC}" "${REEMOTION_PACKAGE_BC}.h")
