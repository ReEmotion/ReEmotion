#pragma once

#include "reemotion/runtime/ee_context.h"
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/runtime/vu0_abi.h"

namespace reemotion::runtime::detail {
// Internal provider operations for SerialMemory-owned views. Only
// ee_syscalls.cpp exports the C ABI; device side effects and validation remain
// in this component.
uint32_t mmio_read(ReEmotionMemoryViewV1 *view, uint64_t address,
                   uint32_t width, ReEmotionB128 *out);
uint32_t mmio_write(ReEmotionMemoryViewV1 *view, uint64_t address,
                    uint32_t width, uint64_t lo, uint64_t hi);
uint32_t vu0_macro(ReEmotionMemoryViewV1 *view, uint32_t opcode,
                   uint32_t destination, uint32_t source, uint32_t target,
                   uint32_t mask);
uint32_t vu0_control_read(ReEmotionMemoryViewV1 *view, uint32_t reg,
                          uint32_t interlock, uint32_t *out);
uint32_t vu0_control_write(ReEmotionMemoryViewV1 *view, uint32_t reg,
                           uint32_t interlock, uint32_t value);
uint32_t vu0_vector_read(ReEmotionMemoryViewV1 *view, uint32_t reg,
                         uint32_t interlock, unsigned __int128 *out);
uint32_t vu0_vector_write(ReEmotionMemoryViewV1 *view, uint32_t reg,
                          uint32_t interlock, uint64_t lo, uint64_t hi);
uint32_t vu0_start(ReEmotionMemoryViewV1 *view, uint32_t pc,
                   ReEmotionVuReplyV1 *reply);
} // namespace reemotion::runtime::detail
