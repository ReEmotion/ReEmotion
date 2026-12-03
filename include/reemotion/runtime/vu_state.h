#ifndef REEMOTION_VU_STATE_H
#define REEMOTION_VU_STATE_H
#include "reemotion/runtime/abi_constants.h"
#include <stddef.h>
#include <stdint.h>
enum { REEMOTION_VU0_MEMORY_BYTES = 4096, REEMOTION_VU1_MEMORY_BYTES = 16384 };
/* Borrowed VIF observation for one synchronous invocation, never persisted in
 * CPU state or a package record. Inputs are sampled by XTOP/XITOP at issue. */
struct ReEmotionVuVifInputs {
  uint32_t top, itop;
};
/* Experimental, host-only state. Not an EE context or serialized IR record. */
struct __attribute__((aligned(REEMOTION_VU_STATE_ALIGNMENT)))
ReEmotionVuStateV7 {
  uint32_t micro_pc;
  uint32_t end_pending; /* 0 normal, 1 end slot, 2 completed */
  uint32_t vf[32][4];
  uint32_t acc[4];
  uint16_t vi[16];
  uint32_t mac, status;
  /* Availability survives block transitions. Source waits age these counters
   * without host delay or extra retirement. ACC values forward independently;
   * this is not a full flag pipeline or an EE elapsed-cycle clock. */
  uint8_t vf_ready[32][4], acc_ready[4], vi_ready[16];
  /* A PairLimit stop in the slot preserves this captured target without
   * re-reading the branch source when execution resumes. */
  uint32_t branch_pending, branch_target, branch_pc;
  /* Marks a VI written by the preceding pair, excluding branch links. */
  uint8_t vi_branch_ready[16], reserved[16];
  /* Four pre-issue VI snapshots implement the experimental conditional-branch
   * old-value window across blocks and engine changes. cursor is the next ring
   * slot; count saturates at four. Source waits advance this history as well.
   * See doc/vu-execution.md for the emulator-derived policy and its limits. */
  uint16_t vi_history[4][16];
  uint32_t vi_history_count, vi_history_cursor, history_reserved[2];
  /* Raw32 I storage: an I-pair replaces this only after its upper operands
   * have been captured. Arithmetic normalizes inputs; LOI itself does not. */
  uint32_t scalar_i, scalar_reserved[3];
  /* Published Q is distinct from the pending FDIV result. Ordinary Q reads do
   * not interlock. q_ready counts pre-issue steps until result/D/I publication;
   * zero requires empty pending storage. See doc/vu-execution.md. */
  uint32_t scalar_q, q_pending, q_ready, q_flags;
  /* Published clip and latest issued clip differ during the four-step flag
   * pipeline. Each row is mac/status/clip/kind/remaining; only flag_count
   * compact rows are active, and all unused storage must be zero. */
  uint32_t clip, clip_working, flag_pending[4][5], flag_count, flag_reserved;
  /* R stores only the raw23 mantissa. Transfers synthesize exponent127;
   * arithmetic normalization must not alter RINIT/RXOR's source bits. */
  uint32_t scalar_r, random_reserved[3];
};
enum ReEmotionVuExitV7 {
  REEMOTION_VU_COMPLETED = 0,
  REEMOTION_VU_BYTE_MISMATCH = 1,
  REEMOTION_VU_UNSUPPORTED = 2,
  REEMOTION_VU_NEXT = 3,
  REEMOTION_VU_PAIR_LIMIT = 4,
  REEMOTION_VU_FAILURE = 5
};
struct ReEmotionVuReplyV1 {
  /* Only committed pairs count. stop_pc identifies the next boundary, so a
   * caller can continue a partial block without replaying its prefix. */
  uint64_t retired;
  uint32_t stop_pc, reserved;
};
/* Decoded execution inputs, never copied into the PS2 IR wire format. */
enum ReEmotionVuOp {
  REEMOTION_VU_NOP,
  REEMOTION_VU_ADD,
  REEMOTION_VU_SUB,
  REEMOTION_VU_MUL,
  REEMOTION_VU_MULA,
  REEMOTION_VU_MADDA,
  REEMOTION_VU_MADD,
  REEMOTION_VU_LQ,
  REEMOTION_VU_SQ,
  REEMOTION_VU_MOVE,
  REEMOTION_VU_MR32,
  REEMOTION_VU_MFIR,
  REEMOTION_VU_MTIR,
  REEMOTION_VU_IADD,
  REEMOTION_VU_IADDI,
  REEMOTION_VU_IADDIU,
  REEMOTION_VU_ISUB,
  REEMOTION_VU_IAND,
  REEMOTION_VU_IOR,
  REEMOTION_VU_B,
  REEMOTION_VU_BAL,
  REEMOTION_VU_IBEQ,
  REEMOTION_VU_IBNE,
  REEMOTION_VU_IBLTZ,
  REEMOTION_VU_IBGTZ,
  REEMOTION_VU_IBLEZ,
  REEMOTION_VU_IBGEZ,
  REEMOTION_VU_JR,
  REEMOTION_VU_JALR,
  REEMOTION_VU_ADDA,
  REEMOTION_VU_SUBA,
  REEMOTION_VU_MSUB,
  REEMOTION_VU_MSUBA,
  REEMOTION_VU_LOI,
  REEMOTION_VU_ISUBIU,
  REEMOTION_VU_ILW,
  REEMOTION_VU_ISW,
  REEMOTION_VU_ILWR,
  REEMOTION_VU_ISWR,
  REEMOTION_VU_LQI,
  REEMOTION_VU_SQI,
  REEMOTION_VU_LQD,
  REEMOTION_VU_SQD,
  REEMOTION_VU_ABS,
  REEMOTION_VU_MAX,
  REEMOTION_VU_MINI,
  REEMOTION_VU_FTOI,
  REEMOTION_VU_ITOF,
  REEMOTION_VU_OPMULA,
  REEMOTION_VU_OPMSUB,
  REEMOTION_VU_DIV,
  REEMOTION_VU_SQRT,
  REEMOTION_VU_RSQRT,
  REEMOTION_VU_WAITQ,
  REEMOTION_VU_CLIP,
  REEMOTION_VU_FCAND,
  REEMOTION_VU_FCEQ,
  REEMOTION_VU_FCOR,
  REEMOTION_VU_FCGET,
  REEMOTION_VU_FCSET,
  REEMOTION_VU_FMAND,
  REEMOTION_VU_FMEQ,
  REEMOTION_VU_FMOR,
  REEMOTION_VU_FSAND,
  REEMOTION_VU_FSEQ,
  REEMOTION_VU_FSOR,
  REEMOTION_VU_FSSET,
  REEMOTION_VU_RGET,
  REEMOTION_VU_RNEXT,
  REEMOTION_VU_RINIT,
  REEMOTION_VU_RXOR,
  REEMOTION_VU_XTOP,
  REEMOTION_VU_XITOP,
  REEMOTION_VU_XGKICK
};
enum ReEmotionVuComponent {
  REEMOTION_VU_COMPONENT_X = 0,
  REEMOTION_VU_COMPONENT_Y = 1,
  REEMOTION_VU_COMPONENT_Z = 2,
  REEMOTION_VU_COMPONENT_W = 3,
  REEMOTION_VU_COMPONENT_VECTOR = 4,
  REEMOTION_VU_COMPONENT_I = 5,
  REEMOTION_VU_COMPONENT_Q = 6
};
struct ReEmotionVuOperationV1 {
  /* Upper component selects a VF lane, vector, I or Q. Lower FDIV uses
   * component=fsf and immediate=ftf; destination/mask are zero. These decoded
   * host-only inputs own no pointers and are not serialized wire records. */
  uint32_t opcode, destination, source, target, mask, component;
  int32_t immediate;
};
#ifdef __cplusplus
static_assert(sizeof(ReEmotionVuStateV7) == REEMOTION_VU_STATE_BYTES &&
              alignof(ReEmotionVuStateV7) == REEMOTION_VU_STATE_ALIGNMENT);
static_assert(sizeof(ReEmotionVuOperationV1) == REEMOTION_VU_OPERATION_BYTES);
static_assert(sizeof(ReEmotionVuReplyV1) == REEMOTION_VU_REPLY_BYTES &&
              alignof(ReEmotionVuReplyV1) == REEMOTION_VU_REPLY_ALIGNMENT);
#else
_Static_assert(sizeof(struct ReEmotionVuStateV7) == REEMOTION_VU_STATE_BYTES,
               "VU state size");
_Static_assert(_Alignof(struct ReEmotionVuStateV7) ==
                   REEMOTION_VU_STATE_ALIGNMENT,
               "VU state alignment");
_Static_assert(sizeof(struct ReEmotionVuOperationV1) ==
                   REEMOTION_VU_OPERATION_BYTES,
               "VU operation size");
_Static_assert(sizeof(struct ReEmotionVuReplyV1) == REEMOTION_VU_REPLY_BYTES &&
                   _Alignof(struct ReEmotionVuReplyV1) ==
                       REEMOTION_VU_REPLY_ALIGNMENT,
               "VU reply layout");
#endif
#define REEMOTION_VU_OFFSET(field, offset)                                     \
  REEMOTION_VU_ASSERT(offsetof(struct ReEmotionVuStateV7, field) == offset,    \
                      "VU field offset")
#ifdef __cplusplus
#define REEMOTION_VU_ASSERT static_assert
#else
#define REEMOTION_VU_ASSERT _Static_assert
#endif
REEMOTION_VU_ASSERT(sizeof(struct ReEmotionVuVifInputs) ==
                            REEMOTION_VU_VIF_INPUT_BYTES &&
                        offsetof(struct ReEmotionVuVifInputs, itop) == 4,
                    "VU VIF inputs layout");
REEMOTION_VU_OFFSET(vf, 8);
REEMOTION_VU_OFFSET(acc, 520);
REEMOTION_VU_OFFSET(vi, 536);
REEMOTION_VU_OFFSET(mac, 568);
REEMOTION_VU_OFFSET(status, 572);
REEMOTION_VU_OFFSET(vf_ready, 576);
REEMOTION_VU_OFFSET(acc_ready, 704);
REEMOTION_VU_OFFSET(vi_ready, 708);
REEMOTION_VU_OFFSET(branch_pending, 724);
REEMOTION_VU_OFFSET(branch_target, 728);
REEMOTION_VU_OFFSET(branch_pc, 732);
REEMOTION_VU_OFFSET(vi_branch_ready, 736);
REEMOTION_VU_OFFSET(reserved, 752);
REEMOTION_VU_OFFSET(vi_history, 768);
REEMOTION_VU_OFFSET(vi_history_count, 896);
REEMOTION_VU_OFFSET(vi_history_cursor, 900);
REEMOTION_VU_OFFSET(history_reserved, 904);
REEMOTION_VU_OFFSET(scalar_i, 912);
REEMOTION_VU_OFFSET(scalar_reserved, 916);
REEMOTION_VU_OFFSET(scalar_q, 928);
REEMOTION_VU_OFFSET(q_pending, 932);
REEMOTION_VU_OFFSET(q_ready, 936);
REEMOTION_VU_OFFSET(q_flags, 940);
REEMOTION_VU_OFFSET(clip, 944);
REEMOTION_VU_OFFSET(clip_working, 948);
REEMOTION_VU_OFFSET(flag_pending, 952);
REEMOTION_VU_OFFSET(flag_count, 1032);
REEMOTION_VU_OFFSET(flag_reserved, 1036);
REEMOTION_VU_OFFSET(scalar_r, 1040);
REEMOTION_VU_OFFSET(random_reserved, 1044);
#undef REEMOTION_VU_OFFSET
#undef REEMOTION_VU_ASSERT
#endif
