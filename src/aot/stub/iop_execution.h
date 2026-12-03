#ifndef REEMOTION_IOP_EXECUTION_H
#define REEMOTION_IOP_EXECUTION_H
#include "reemotion/ps2/iop_cycles.h"
#include "reemotion/runtime/iop_abi.h"
#include <limits.h>

static inline uint32_t reemotion_iop_exception_v1(ReEmotionIopCpuV1 *s,
                                                  uint32_t cause) {
  s->cause = (s->cause & ~0x8000007cu) | (cause << 2) |
             (s->branch_pending ? 0x80000000u : 0);
  s->epc = s->branch_pending ? s->branch_pc : s->pc;
  s->status = (s->status & ~63u) | ((s->status << 2) & 63u);
  s->pc = (s->status & 0x400000) ? 0xbfc00180u : 0x80000080u;
  s->branch_pending = 0;
  if (s->load_pending && s->load_reg)
    s->gpr[s->load_reg] = s->load_value;
  s->load_pending = 0;
  s->gpr[0] = 0;
  return 2;
}

/* Shared by interpretation and generated native code. Locals capture sources
 * before pending-load completion; current writeback wins an overlapping load.
 * A memory callback failure leaves the current instruction uncommitted. */
static inline uint32_t
reemotion_iop_native_state_valid_v1(const ReEmotionIopMachineV1 *m,
                                    const ReEmotionIopCpuV1 *s) {
  return m->layout == REEMOTION_IOP_MACHINE_LAYOUT && m->bytes == sizeof(*m) &&
         !m->reserved && m->read && m->write && !s->reserved[0] &&
         !s->reserved[1] && s->load_pending <= 1 && s->load_reg <= 31 &&
         s->branch_pending <= 1;
}

static inline uint32_t reemotion_iop_execute_core_v1(ReEmotionIopMachineV1 *m,
                                                     ReEmotionIopCpuV1 *s,
                                                     uint32_t word,
                                                     uint32_t checked,
                                                     uint32_t cycles) {
  const uint32_t op = word >> 26, fn = word & 63, rs = (word >> 21) & 31,
                 rt = (word >> 16) & 31, rd = (word >> 11) & 31,
                 sa = (word >> 6) & 31, a = rs ? s->gpr[rs] : 0,
                 b = rt ? s->gpr[rt] : 0, pc = s->pc,
                 imm = (uint32_t)(int32_t)(int16_t)word;
  uint32_t value = 0, dest = rt, write = 1, load = 0, branch = 0,
           target = pc + 8, width = 0, address = a + imm, store = 0, hi = s->hi,
           lo = s->lo, status = 0;
  if (!m->remaining)
    return 0;
  if (checked && !reemotion_iop_native_state_valid_v1(m, s))
    return 4;
  if (s->retired == UINT64_MAX || m->retired == UINT64_MAX)
    return 4;
  if (m->remaining < cycles)
    return 1; /* Owner carries a partial instruction's cycle charge. */
  if (!op) {
    dest = rd;
    switch (fn) {
    case 0:
      if (rs)
        return 3;
      value = b << sa;
      break;
    case 2:
      if (rs)
        return 3;
      value = b >> sa;
      break;
    case 3:
      if (rs)
        return 3;
      value = (uint32_t)((int32_t)b >> sa);
      break;
    case 4:
      if (sa)
        return 3;
      value = b << (a & 31);
      break;
    case 6:
      if (sa)
        return 3;
      value = b >> (a & 31);
      break;
    case 7:
      if (sa)
        return 3;
      value = (uint32_t)((int32_t)b >> (a & 31));
      break;
    case 8:
    case 9:
      if (rt || sa || (fn == 8 && rd))
        return 3;
      branch = 1;
      target = a;
      value = pc + 8;
      write = fn == 9;
      break;
    case 12:
      return reemotion_iop_exception_v1(s, 8);
    case 13:
      return reemotion_iop_exception_v1(s, 9);
    case 16:
      if (rs || rt || sa)
        return 3;
      value = hi;
      break;
    case 17:
      if (rt || rd || sa)
        return 3;
      hi = a;
      write = 0;
      break;
    case 18:
      if (rs || rt || sa)
        return 3;
      value = lo;
      break;
    case 19:
      if (rt || rd || sa)
        return 3;
      lo = a;
      write = 0;
      break;
    case 24:
    case 25: {
      if (rd || sa)
        return 3;
      uint64_t product = fn == 24 ? (uint64_t)((int64_t)(int32_t)a * (int32_t)b)
                                  : (uint64_t)a * b;
      lo = (uint32_t)product;
      hi = (uint32_t)(product >> 32);
      write = 0;
      break;
    }
    case 26:
    case 27:
      if (rd || sa)
        return 3;
      if (!b) {
        lo = fn == 26 && (int32_t)a < 0 ? 1 : UINT32_MAX;
        hi = a;
      } else if (fn == 26 && a == 0x80000000 && b == UINT32_MAX) {
        lo = a;
        hi = 0;
      } else if (fn == 26) {
        lo = (uint32_t)((int32_t)a / (int32_t)b);
        hi = (uint32_t)((int32_t)a % (int32_t)b);
      } else {
        lo = a / b;
        hi = a % b;
      }
      write = 0;
      break;
    case 32:
    case 33:
      if (sa)
        return 3;
      value = a + b;
      if (fn == 32 && (~(a ^ b) & (a ^ value) & 0x80000000))
        return reemotion_iop_exception_v1(s, 12);
      break;
    case 34:
    case 35:
      if (sa)
        return 3;
      value = a - b;
      if (fn == 34 && ((a ^ b) & (a ^ value) & 0x80000000))
        return reemotion_iop_exception_v1(s, 12);
      break;
    case 36:
      if (sa)
        return 3;
      value = a & b;
      break;
    case 37:
      if (sa)
        return 3;
      value = a | b;
      break;
    case 38:
      if (sa)
        return 3;
      value = a ^ b;
      break;
    case 39:
      if (sa)
        return 3;
      value = ~(a | b);
      break;
    case 42:
      if (sa)
        return 3;
      value = (int32_t)a < (int32_t)b;
      break;
    case 43:
      if (sa)
        return 3;
      value = a < b;
      break;
    default:
      return 3;
    }
  } else
    switch (op) {
    case 1:
      if (rt != 0 && rt != 1 && rt != 16 && rt != 17)
        return 3;
      branch = 1;
      if (((int32_t)a < 0) == !(rt & 1))
        target = pc + 4 + imm * 4;
      write = (rt & 16) != 0;
      dest = 31;
      value = pc + 8;
      break;
    case 2:
    case 3:
      branch = 1;
      target = ((pc + 4) & 0xf0000000) | ((word & 0x3ffffff) << 2);
      dest = 31;
      value = pc + 8;
      write = op == 3;
      break;
    case 4:
    case 5:
    case 6:
    case 7:
      if ((op == 6 || op == 7) && rt)
        return 3;
      branch = 1;
      write = 0;
      if ((op == 4 && a == b) || (op == 5 && a != b) ||
          (op == 6 && (int32_t)a <= 0) || (op == 7 && (int32_t)a > 0))
        target = pc + 4 + imm * 4;
      break;
    case 8:
    case 9:
      value = a + imm;
      if (op == 8 && (~(a ^ imm) & (a ^ value) & 0x80000000))
        return reemotion_iop_exception_v1(s, 12);
      break;
    case 10:
      value = (int32_t)a < (int32_t)imm;
      break;
    case 11:
      value = a < imm;
      break;
    case 12:
      value = a & (word & 0xffff);
      break;
    case 13:
      value = a | (word & 0xffff);
      break;
    case 14:
      value = a ^ (word & 0xffff);
      break;
    case 15:
      if (rs)
        return 3;
      value = word << 16;
      break;
    case 16:
      if (rs == 0 && !(word & 0x7ff) &&
          (rd == 12 || rd == 13 || rd == 14 || rd == 15)) {
        value = rd == 12   ? s->status
                : rd == 13 ? s->cause
                : rd == 14 ? s->epc
                           : 0x1f;
        load = 1;
        write = 0;
      } else if (rs == 4 && !(word & 0x7ff) &&
                 (rd == 12 || rd == 13 || rd == 14)) {
        write = 0;
      } else if (word == 0x42000010)
        write = 0;
      else
        return 3;
      break;
    case 32:
    case 33:
    case 35:
    case 36:
    case 37:
      width = op == 32 || op == 36 ? 1 : op == 35 ? 4 : 2;
      if (address & (width - 1))
        return reemotion_iop_exception_v1(s, 4);
      status = m->read(m->owner, address, width, &value);
      if (status)
        return status;
      if (op == 32)
        value = (uint32_t)(int32_t)(int8_t)value;
      if (op == 33)
        value = (uint32_t)(int32_t)(int16_t)value;
      load = 1;
      write = 0;
      break;
    case 34:
    case 38: {
      uint32_t memory = 0, shift = (address & 3) * 8;
      status = m->read(m->owner, address & ~3u, 4, &memory);
      if (status)
        return status;
      const uint32_t merge =
          s->load_pending && s->load_reg == rt ? s->load_value : b;
      value = op == 34
                  ? (merge & (0x00ffffffu >> shift)) | (memory << (24 - shift))
                  : (merge & (0xffffff00u << (24 - shift))) | (memory >> shift);
      load = 1;
      write = 0;
      break;
    }
    case 40:
    case 41:
    case 43:
      width = op == 40 ? 1 : op == 41 ? 2 : 4;
      if (address & (width - 1))
        return reemotion_iop_exception_v1(s, 5);
      store = 1;
      write = 0;
      value = b;
      break;
    case 42:
    case 46: {
      uint32_t memory = 0, shift = (address & 3) * 8;
      /* A read/modify/write must not issue a device read before a rejected
       * device write. This profile supports merged stores in RAM only. */
      uint32_t physical = address;
      if (physical >= 0x80000000u && physical < 0xc0000000u)
        physical &= 0x1fffffffu;
      if (physical >= 0x200000u)
        return 3;
      status = m->read(m->owner, address & ~3u, 4, &memory);
      if (status)
        return status;
      value = op == 42
                  ? (memory & (0xffffff00u << shift)) | (b >> (24 - shift))
                  : (memory & (0x00ffffffu >> (24 - shift))) | (b << shift);
      address &= ~3u;
      width = 4;
      store = 1;
      write = 0;
      break;
    }
    default:
      return 3;
    }
  if (branch && s->branch_pending)
    return 3;
  if (store) {
    status = m->write(m->owner, address, width, value);
    if (status)
      return status;
  }
  if (s->load_pending && s->load_reg)
    s->gpr[s->load_reg] = s->load_value;
  s->load_pending = load;
  if (load) {
    s->load_reg = rt;
    s->load_value = value;
  }
  if (write && dest)
    s->gpr[dest] = value;
  s->hi = hi;
  s->lo = lo;
  if (op == 16 && rs == 4) {
    if (rd == 12)
      s->status = b;
    if (rd == 13)
      s->cause = (s->cause & ~0x300u) | (b & 0x300);
    if (rd == 14)
      s->epc = b;
  }
  if (word == 0x42000010)
    s->status = (s->status & ~15u) | ((s->status >> 2) & 15);
  s->pc = s->branch_pending ? s->branch_target : pc + 4;
  s->branch_pending = branch;
  if (branch) {
    s->branch_target = target;
    s->branch_pc = pc;
  }
  s->gpr[0] = 0;
  ++s->retired;
  ++m->retired;
  m->remaining -= cycles;
  return 0;
}
static inline uint32_t reemotion_iop_execute_word_v1(ReEmotionIopMachineV1 *m,
                                                     ReEmotionIopCpuV1 *s,
                                                     uint32_t word) {
  return reemotion_iop_execute_core_v1(
      m, s, word, 1, reemotion_iop_instruction_cycles_v1(word));
}
#endif
