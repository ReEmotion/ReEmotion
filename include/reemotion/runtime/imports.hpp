#pragma once
#include "reemotion/runtime/hle_abi.h"
#include "reemotion/runtime/machine_abi.h"
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/runtime/profiling_abi.h"
#include "reemotion/runtime/vu0_abi.h"
#include <array>
#include <cstdint>
#include <string_view>
namespace reemotion::runtime {
// IDs 1..3 belong to the previous service/native-entry draft.
inline constexpr std::uint32_t native_entry_signature = 17;
struct ImportContract {
  std::string_view name;
  std::uint32_t signature, abi_version, view_layout, context_layout;
  std::uint64_t provider_contract;
  std::uint32_t input_bytes, output_bytes;
};
inline constexpr std::array memory_imports{
    ImportContract{"reemotion_mmio_read_v1", 5, 0x10000,
                   REEMOTION_MEMORY_VIEW_LAYOUT, 0, 0x4d4d494f00000002ULL,
                   REEMOTION_MEMORY_VIEW_BYTES, 16},
    ImportContract{"reemotion_mmio_write_v1", 6, 0x10000,
                   REEMOTION_MEMORY_VIEW_LAYOUT, 0, 0x4d4d494f00000002ULL,
                   REEMOTION_MEMORY_VIEW_BYTES, 0}};
inline constexpr ImportContract syscall_import{"reemotion_ee_syscall_v2",
                                               8,
                                               0x20000,
                                               0,
                                               REEMOTION_EE_CONTEXT_LAYOUT,
                                               0x484c455359530002ULL,
                                               0,
                                               REEMOTION_SERVICE_REPLY_BYTES};
inline constexpr ImportContract clock_import{
    "reemotion_ee_clock_v2", 18, 0x20000, 0, 0, 0x4545434c4b000005ULL,
    REEMOTION_MACHINE_BYTES, 0};
inline constexpr ImportContract interrupt_import{"reemotion_ee_interrupt_v1",
                                                 23,
                                                 0x10000,
                                                 REEMOTION_MEMORY_VIEW_LAYOUT,
                                                 REEMOTION_EE_CONTEXT_LAYOUT,
                                                 0x4545494e54000002ULL,
                                                 REEMOTION_MACHINE_BYTES,
                                                 REEMOTION_EE_CONTEXT_BYTES};
inline constexpr std::array vu0_imports{
    ImportContract{"reemotion_vu0_start_v1", 10, 0x10000,
                   REEMOTION_MEMORY_VIEW_LAYOUT, 0, 0x5655300000000002ULL,
                   REEMOTION_MEMORY_VIEW_BYTES, REEMOTION_VU_REPLY_BYTES},
    ImportContract{"reemotion_vu0_control_read_v1", 11, 0x10000,
                   REEMOTION_MEMORY_VIEW_LAYOUT, 0, 0x5655300000000002ULL,
                   REEMOTION_MEMORY_VIEW_BYTES, 4},
    ImportContract{"reemotion_vu0_control_write_v1", 12, 0x10000,
                   REEMOTION_MEMORY_VIEW_LAYOUT, 0, 0x5655300000000002ULL,
                   REEMOTION_MEMORY_VIEW_BYTES, 0},
    ImportContract{"reemotion_vu0_vector_read_v1", 13, 0x10000,
                   REEMOTION_MEMORY_VIEW_LAYOUT, 0, 0x5655300000000002ULL,
                   REEMOTION_MEMORY_VIEW_BYTES, 16},
    ImportContract{"reemotion_vu0_vector_write_v1", 14, 0x10000,
                   REEMOTION_MEMORY_VIEW_LAYOUT, 0, 0x5655300000000002ULL,
                   REEMOTION_MEMORY_VIEW_BYTES, 0},
    ImportContract{"reemotion_vu0_macro_v1", 15, 0x10000,
                   REEMOTION_MEMORY_VIEW_LAYOUT, 0, 0x5655300000000002ULL,
                   REEMOTION_MEMORY_VIEW_BYTES, 0}};
inline constexpr std::array direct_hle_imports{
#define REEMOTION_HLE_SIG_0 19
#define REEMOTION_HLE_SIG_1 20
#define REEMOTION_HLE_SIG_2 21
#define REEMOTION_HLE_SIG_5 22
#define REEMOTION_HLE_SERVICE(selector, name, count)                           \
  ImportContract{"reemotion_hle_" #name "_v1",                                 \
                 REEMOTION_HLE_SIG_##count,                                    \
                 0x10000,                                                      \
                 0,                                                            \
                 0,                                                            \
                 0x484c455350000001ULL,                                        \
                 0,                                                            \
                 REEMOTION_SERVICE_REPLY_BYTES},
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
#undef REEMOTION_HLE_SIG_0
#undef REEMOTION_HLE_SIG_1
#undef REEMOTION_HLE_SIG_2
#undef REEMOTION_HLE_SIG_5
};
inline constexpr std::array profiling_imports{
    ImportContract{"reemotion_profile_begin_v1", 27, 0x10000, 0, 0,
                   0x50524f46494c0001ULL, 0, 8},
    ImportContract{"reemotion_profile_end_v1", 28, 0x10000, 0, 0,
                   0x50524f46494c0001ULL, 0, 0}};
inline constexpr ImportContract intc_wait_import{
    "reemotion_ee_intc_wait_v1", 29, 0x10000, 0, 0, 0x494e544357540001ULL,
    REEMOTION_MACHINE_BYTES,     0};
inline constexpr ImportContract poll_wait_import{
    "reemotion_ee_poll_wait_v1", 30, 0x10000, 0, 0, 0x504f4c4c57540001ULL,
    REEMOTION_MACHINE_BYTES,     8};
inline constexpr std::array runtime_imports{
    poll_wait_import,     intc_wait_import,  profiling_imports[0],
    profiling_imports[1], memory_imports[0], memory_imports[1],
    syscall_import,       vu0_imports[0],    vu0_imports[1],
    vu0_imports[2],       vu0_imports[3],    vu0_imports[4],
    vu0_imports[5],       clock_import,      interrupt_import,
#define REEMOTION_HLE_SERVICE(selector, name, count)                           \
  ImportContract{"reemotion_hle_" #name "_v1",                                 \
                 count == 0   ? 19u                                            \
                 : count == 1 ? 20u                                            \
                 : count == 2 ? 21u                                            \
                              : 22u,                                           \
                 0x10000,                                                      \
                 0,                                                            \
                 0,                                                            \
                 0x484c455350000001ULL,                                        \
                 0,                                                            \
                 REEMOTION_SERVICE_REPLY_BYTES},
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
};
struct Vu0Exports {
  decltype(&reemotion_vu0_start_v1) start{};
  decltype(&reemotion_vu0_control_read_v1) read{};
  decltype(&reemotion_vu0_control_write_v1) write{};
  decltype(&reemotion_vu0_vector_read_v1) vector_read{};
  decltype(&reemotion_vu0_vector_write_v1) vector_write{};
  decltype(&reemotion_vu0_macro_v1) macro{};
};
static_assert(sizeof(ReEmotionMemoryViewV1) == REEMOTION_MEMORY_VIEW_BYTES);
using MmioRead = decltype(&reemotion_mmio_read_v1);
using MmioWrite = decltype(&reemotion_mmio_write_v1);
// The future Runtime registry uses these exact types when registering
// addresses.
struct MemoryExports {
  MmioRead read;
  MmioWrite write;
  // Machine-bound quota export; required only when explicitly imported.
  decltype(&reemotion_ee_clock_v2) clock{};
};
using HleSyscall = decltype(&reemotion_ee_syscall_v2);
// Optional exports are bound only when imported by the accepted package.
struct HleExports {
  HleSyscall syscall{};
#define REEMOTION_HLE_SERVICE(selector, name, count)                           \
  decltype(&reemotion_hle_##name##_v1) name{};
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
  decltype(&reemotion_ee_interrupt_v1) interrupt{};
  decltype(&reemotion_ee_intc_wait_v1) intc_wait{};
  decltype(&reemotion_ee_poll_wait_v1) poll_wait{};
};
inline HleExports default_hle_exports() {
  return {
      reemotion_ee_syscall_v2,
#define REEMOTION_HLE_SERVICE(selector, name, count) reemotion_hle_##name##_v1,
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
      reemotion_ee_interrupt_v1,
      reemotion_ee_intc_wait_v1,
      reemotion_ee_poll_wait_v1,
  };
}
} // namespace reemotion::runtime
