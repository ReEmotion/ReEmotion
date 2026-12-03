#ifndef REEMOTION_VU0_ABI_H
#define REEMOTION_VU0_ABI_H
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/runtime/vu_state.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Synchronous, context-free VU0 services. 0 completed, 3 unsupported before
 * effects, 4 terminal failure. A failed start with retired pairs must never be
 * replayed. Control failures leave state and output unchanged. No EE callbacks,
 * CPU access, scheduling or retained output pointers. View layout2 is required.
 */
uint32_t reemotion_vu0_start_v1(struct ReEmotionMemoryViewV1 *,
                                uint32_t micro_pc, struct ReEmotionVuReplyV1 *);
uint32_t reemotion_vu0_control_read_v1(struct ReEmotionMemoryViewV1 *,
                                       uint32_t reg, uint32_t interlock,
                                       uint32_t *out);
uint32_t reemotion_vu0_control_write_v1(struct ReEmotionMemoryViewV1 *,
                                        uint32_t reg, uint32_t interlock,
                                        uint32_t value);
/* Raw VF transfers, not arithmetic. read leaves state unchanged; successful
 * write replaces four lanes (VF00 discards it). Outputs are borrowed only for
 * this call. Synchronous interlock0/1 is accepted; busy/failed devices reject.
 * Nonzero status leaves VF and output unchanged. Explicit write halves avoid
 * target-specific by-value128 ABI coercion. */
uint32_t reemotion_vu0_vector_read_v1(struct ReEmotionMemoryViewV1 *,
                                      uint32_t reg, uint32_t interlock,
                                      unsigned __int128 *out);
uint32_t reemotion_vu0_vector_write_v1(struct ReEmotionMemoryViewV1 *,
                                       uint32_t reg, uint32_t interlock,
                                       uint64_t bits_lo, uint64_t bits_hi);
/* Synchronous macro operations, independent of MicroMem/TPC. Operands are
 * validated before any device effect; errors cannot replay a partial store.
 * SQI/ISWR use destination as the stored VF/VI and source as the VI address.
 * ACC writers require destination=0; source/target remain VF indices. MADD
 * and MSUB use a VF destination and read the implicit ACC without writing it.
 * Bits7:0 select the base kind. Bits10:8 are0 for vectors or1..4 for ft.x/y/z/w
 * broadcast,5 for I or6 for published Q. Scalar forms require target=0;
 * Q is not valid for MAX/MINI. Only upper kinds accept these selectors. Other
 * bits and combinations are unsupported before effects. No raw instruction
 * decoder or EE context is part of this interface.
 * DIV/RSQRT use destination=fs component, source=fs, target=ft, mask=ft
 * component. SQRT requires destination/source0 and uses target/mask for ft.
 * WAITQ requires all operands0. These kinds prohibit scalar/broadcast bits;
 * they interlock a pending Q and publish their result/D/I before returning.
 * They preserve VF/VI/ACC/DataMem/TPC and never imply a host timing wait.
 * ABS/FTOI/ITOF/MOVE/MR32 use destination/source VF and mask0..15. target
 * is a conversion scale0/4/12/15 for FTOI/ITOF, otherwise0. No selector is
 * accepted. Outer products require mask14; OPMULA fixes destination0 and
 * OPMSUB uses a VF destination. NOP requires all operands0.
 * IADDI uses VI destination/source, target=encoded imm5, mask0. MFIR uses
 * VF destination/VI source, target0 and a lane mask. MTIR uses VI destination/
 * VF source, target0 and mask=component0..3. LQI/LQD/SQD/ILWR use VF/VI
 * destination and VI source address, target0, mask0..15. RGET/RNEXT use VF
 * destination with source/target0 and a lane mask. RINIT/RXOR require
 * destination/target0, VF source and mask=component0..3. CLIP requires
 * destination0, VF source/target and mask14. All these kinds require selector0.
 * No selected ILWR lane leaves VI unchanged; RNEXT always advances R. */
enum ReEmotionVuMacroV1 {
  REEMOTION_VU_MACRO_SUB = 1,
  REEMOTION_VU_MACRO_IADD = 2,
  REEMOTION_VU_MACRO_SQI = 3,
  REEMOTION_VU_MACRO_ISWR = 4,
  REEMOTION_VU_MACRO_ADD = 5,
  REEMOTION_VU_MACRO_MUL = 6,
  REEMOTION_VU_MACRO_MAX = 7,
  REEMOTION_VU_MACRO_MINI = 8,
  REEMOTION_VU_MACRO_ISUB = 9,
  REEMOTION_VU_MACRO_IAND = 10,
  REEMOTION_VU_MACRO_IOR = 11,
  REEMOTION_VU_MACRO_MADD = 12,
  REEMOTION_VU_MACRO_MSUB = 13,
  REEMOTION_VU_MACRO_ADDA = 14,
  REEMOTION_VU_MACRO_SUBA = 15,
  REEMOTION_VU_MACRO_MULA = 16,
  REEMOTION_VU_MACRO_MADDA = 17,
  REEMOTION_VU_MACRO_MSUBA = 18,
  REEMOTION_VU_MACRO_DIV = 19,
  REEMOTION_VU_MACRO_SQRT = 20,
  REEMOTION_VU_MACRO_RSQRT = 21,
  REEMOTION_VU_MACRO_WAITQ = 22,
  REEMOTION_VU_MACRO_ABS = 23,
  REEMOTION_VU_MACRO_FTOI = 24,
  REEMOTION_VU_MACRO_ITOF = 25,
  REEMOTION_VU_MACRO_MOVE = 26,
  REEMOTION_VU_MACRO_MR32 = 27,
  REEMOTION_VU_MACRO_OPMULA = 28,
  REEMOTION_VU_MACRO_OPMSUB = 29,
  REEMOTION_VU_MACRO_NOP = 30,
  REEMOTION_VU_MACRO_IADDI = 31,
  REEMOTION_VU_MACRO_MFIR = 32,
  REEMOTION_VU_MACRO_MTIR = 33,
  REEMOTION_VU_MACRO_LQI = 34,
  REEMOTION_VU_MACRO_LQD = 35,
  REEMOTION_VU_MACRO_SQD = 36,
  REEMOTION_VU_MACRO_ILWR = 37,
  REEMOTION_VU_MACRO_RGET = 38,
  REEMOTION_VU_MACRO_RNEXT = 39,
  REEMOTION_VU_MACRO_RINIT = 40,
  REEMOTION_VU_MACRO_RXOR = 41,
  REEMOTION_VU_MACRO_CLIP = 42
};
enum ReEmotionVuMacroBroadcastV1 {
  REEMOTION_VU_MACRO_BROADCAST_X = 0x100,
  REEMOTION_VU_MACRO_BROADCAST_Y = 0x200,
  REEMOTION_VU_MACRO_BROADCAST_Z = 0x300,
  REEMOTION_VU_MACRO_BROADCAST_W = 0x400,
  REEMOTION_VU_MACRO_SCALAR_I = 0x500,
  REEMOTION_VU_MACRO_SCALAR_Q = 0x600
};
uint32_t reemotion_vu0_macro_v1(struct ReEmotionMemoryViewV1 *, uint32_t opcode,
                                uint32_t destination, uint32_t source,
                                uint32_t target, uint32_t mask);
#ifdef __cplusplus
}
#endif
#endif
