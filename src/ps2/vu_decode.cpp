#include "reemotion/ps2/vu_decode.hpp"
#include <iomanip>
#include <sstream>
namespace reemotion::ps2 {
Result<VuPair, VuDecodeError> decode_vu_pair(std::uint32_t lo, std::uint32_t hi,
                                             std::uint32_t pc) {
  auto fail = [&](VuDecodeErrorKind kind,
                  const char *message) -> Result<VuPair, VuDecodeError> {
    return failure(VuDecodeError{kind, pc, message});
  };
  if (pc & 7)
    return fail(VuDecodeErrorKind::unaligned_pc,
                "VU micro-PC must be eight-byte aligned");
  VuPair p{};
  p.micro_pc = pc;
  p.raw_lower = lo;
  p.raw_upper = hi;
  // Keep all controls for execution-profile validation. A successfully decoded
  // opcode does not imply that its pipeline/control combination is executable.
  p.controls = hi >> 27;
  if (hi & (3u << 25))
    return fail(VuDecodeErrorKind::reserved_encoding,
                "Reserved VU upper bits25:26");
  auto &u = p.upper;
  // Mask bits run x-to-w from bit 3 to bit 0. component=4 selects matching
  // source lanes; 0..3 instead broadcasts one target lane to the selected
  // lanes.
  u.destination = (hi >> 6) & 31;
  u.source = (hi >> 11) & 31;
  u.target = (hi >> 16) & 31;
  u.mask = (hi >> 21) & 15;
  u.component = 4; // 4 means corresponding vector lane
  const auto upper = hi & 0x07ffffffu;
  const auto fn = upper & 63, special = upper & 0x7ff;
  if (fn == 0x28 || fn == 0x2c || fn == 0x2a || fn == 0x29 || fn == 0x2d) {
    u.opcode = fn == 0x28   ? REEMOTION_VU_ADD
               : fn == 0x2c ? REEMOTION_VU_SUB
               : fn == 0x2a ? REEMOTION_VU_MUL
               : fn == 0x29 ? REEMOTION_VU_MADD
                            : REEMOTION_VU_MSUB;
  } else if (fn < 16 || (fn >= 0x18 && fn < 0x1c)) {
    u.opcode = fn < 4    ? REEMOTION_VU_ADD
               : fn < 8  ? REEMOTION_VU_SUB
               : fn < 12 ? REEMOTION_VU_MADD
               : fn < 16 ? REEMOTION_VU_MSUB
                         : REEMOTION_VU_MUL;
    u.component = fn & 3;
  } else if (fn == 0x22 || fn == 0x26 || fn == 0x1e || fn == 0x23 ||
             fn == 0x27 || fn == 0x20 || fn == 0x24 || fn == 0x1c ||
             fn == 0x21 || fn == 0x25) {
    u.opcode = (fn == 0x22 || fn == 0x20)   ? REEMOTION_VU_ADD
               : (fn == 0x26 || fn == 0x24) ? REEMOTION_VU_SUB
               : (fn == 0x1e || fn == 0x1c) ? REEMOTION_VU_MUL
               : (fn == 0x23 || fn == 0x21) ? REEMOTION_VU_MADD
                                            : REEMOTION_VU_MSUB;
    u.component =
        (fn & 2) ? REEMOTION_VU_COMPONENT_I : REEMOTION_VU_COMPONENT_Q;
  } else if (fn == 0x2b || fn == 0x2f || (fn >= 0x10 && fn < 0x18) ||
             fn == 0x1d || fn == 0x1f) {
    u.opcode = (fn == 0x2b || fn < 0x14 || fn == 0x1d) ? REEMOTION_VU_MAX
                                                       : REEMOTION_VU_MINI;
    if (fn >= 0x10 && fn < 0x18)
      u.component = fn & 3;
    else if (fn == 0x1d || fn == 0x1f)
      u.component = REEMOTION_VU_COMPONENT_I;
  } else if (special == 0x1fd || (special & ~3u) == 0x13c ||
             (special & ~3u) == 0x17c) {
    u.opcode = special == 0x1fd           ? REEMOTION_VU_ABS
               : (special & ~3u) == 0x13c ? REEMOTION_VU_ITOF
                                          : REEMOTION_VU_FTOI;
    if (special != 0x1fd) {
      constexpr int scales[] = {0, 4, 12, 15};
      u.immediate = scales[special & 3];
    }
    // Unary format's ft is the destination; there is no second VF input.
    u.destination = u.target;
    u.target = 0;
  } else if (special == 0x1ff) {
    if (u.mask != 14)
      return fail(VuDecodeErrorKind::reserved_encoding,
                  "VU CLIP requires the xyz mask");
    u.opcode = REEMOTION_VU_CLIP;
    u.destination = 0;
    u.component = REEMOTION_VU_COMPONENT_W;
  } else if (special == 0x2fe || fn == 0x2e) {
    u.opcode = special == 0x2fe ? REEMOTION_VU_OPMULA : REEMOTION_VU_OPMSUB;
    if (u.mask != 14)
      return fail(VuDecodeErrorKind::reserved_encoding,
                  "VU outer-product mask must be xyz");
    if (u.opcode == REEMOTION_VU_OPMULA)
      u.destination = 0;
  } else if (special == 0x2bc || special == 0x2fc || special == 0x2be ||
             special == 0x2bd || special == 0x2fd) {
    u.opcode = special == 0x2bc   ? REEMOTION_VU_ADDA
               : special == 0x2fc ? REEMOTION_VU_SUBA
               : special == 0x2be ? REEMOTION_VU_MULA
               : special == 0x2bd ? REEMOTION_VU_MADDA
                                  : REEMOTION_VU_MSUBA;
    u.destination = 0;
  } else if ((special & ~3u) == 0x03c || (special & ~3u) == 0x07c ||
             (special & ~3u) == 0x0bc || (special & ~3u) == 0x0fc ||
             (special & ~3u) == 0x1bc) {
    u.opcode = (special & ~3u) == 0x03c   ? REEMOTION_VU_ADDA
               : (special & ~3u) == 0x07c ? REEMOTION_VU_SUBA
               : (special & ~3u) == 0x0bc ? REEMOTION_VU_MADDA
               : (special & ~3u) == 0x0fc ? REEMOTION_VU_MSUBA
                                          : REEMOTION_VU_MULA;
    u.component = special & 3;
    u.destination = 0;
  } else if (special == 0x23e || special == 0x27e || special == 0x1fe ||
             special == 0x23f || special == 0x27f || special == 0x23c ||
             special == 0x27c || special == 0x1fc || special == 0x23d ||
             special == 0x27d) {
    u.opcode = (special == 0x23e || special == 0x23c)   ? REEMOTION_VU_ADDA
               : (special == 0x27e || special == 0x27c) ? REEMOTION_VU_SUBA
               : (special == 0x1fe || special == 0x1fc) ? REEMOTION_VU_MULA
               : (special == 0x23f || special == 0x23d) ? REEMOTION_VU_MADDA
                                                        : REEMOTION_VU_MSUBA;
    u.component =
        (special & 2) ? REEMOTION_VU_COMPONENT_I : REEMOTION_VU_COMPONENT_Q;
    u.destination = 0;
  } else if (special == 0x2ff) {
    if (upper != 0x2ff)
      return fail(VuDecodeErrorKind::reserved_encoding,
                  "VU NOP has nonzero fixed fields");
    u = {};
  } else
    return fail(VuDecodeErrorKind::unsupported_encoding,
                "Unsupported VU upper instruction");
  // Scalar I/Q forms encode no VF target: those five bits are fixed zero.
  // ACC destination bits belong to the extended opcode, never a VF write.
  if (u.component >= REEMOTION_VU_COMPONENT_I && u.target)
    return fail(VuDecodeErrorKind::reserved_encoding,
                "VU scalar-I/Q instruction requires a zero target field");
  if (p.controls & 16) {
    // The complete lower word is raw immediate data, even if its bits resemble
    // a reserved instruction or a branch. Upper still reads the preceding I.
    p.lower = {REEMOTION_VU_LOI,
               0,
               0,
               0,
               0,
               REEMOTION_VU_COMPONENT_VECTOR,
               static_cast<std::int32_t>(lo)};
    return p;
  }
  auto &l = p.lower;
  l.source = (lo >> 11) & 31;
  l.target = (lo >> 16) & 31;
  l.destination = (lo >> 6) & 31;
  l.mask = (lo >> 21) & 15;
  l.component = 4;
  const auto major = lo >> 25;
  // Provisional field extraction is shared, but each opcode validates which
  // fields are registers, immediates or fixed bits before returning a record.
  auto vi = [&](unsigned reg) { return reg < 16; };
  if (major <= 1) {
    // Normalize LQ/SQ to (VF, VI base, signed qword displacement) despite their
    // different bit-field positions. DataMem addressing is handled at
    // execution.
    l.opcode = major ? REEMOTION_VU_SQ : REEMOTION_VU_LQ;
    l.destination = major ? l.source : l.target;
    l.source = major ? l.target : l.source;
    l.immediate =
        static_cast<std::int32_t>(lo & 0x7ff) - ((lo & 0x400) ? 2048 : 0);
    if (!vi(l.source))
      return fail(VuDecodeErrorKind::reserved_encoding,
                  "VU load/store base must be VI00..VI15");
  } else if (major == 0x20 || major == 0x21 || major == 0x24 || major == 0x25 ||
             major == 0x28 || major == 0x29 ||
             (major >= 0x2c && major <= 0x2f)) {
    if (l.mask || !vi(l.source) || !vi(l.target))
      return fail(VuDecodeErrorKind::reserved_encoding,
                  "VU control fixed fields or VI register invalid");
    const unsigned is = l.source, it = l.target;
    // For controls, bits 10:6 belong to imm11, not a VF destination. Clear the
    // provisional fields before assigning conditional sources/link registers.
    l = {};
    l.source = is;
    l.target = it;
    l.component = 4;
    l.immediate = static_cast<int>(lo & 0x7ff) - ((lo & 0x400) ? 2048 : 0);
    switch (major) {
    case 0x20:
      l.opcode = REEMOTION_VU_B;
      break;
    case 0x21:
      l.opcode = REEMOTION_VU_BAL;
      l.destination = it;
      break;
    case 0x24:
      l.opcode = REEMOTION_VU_JR;
      break;
    case 0x25:
      l.opcode = REEMOTION_VU_JALR;
      l.destination = it;
      break;
    case 0x28:
      l.opcode = REEMOTION_VU_IBEQ;
      break;
    case 0x29:
      l.opcode = REEMOTION_VU_IBNE;
      break;
    case 0x2c:
      l.opcode = REEMOTION_VU_IBLTZ;
      break;
    case 0x2d:
      l.opcode = REEMOTION_VU_IBGTZ;
      break;
    case 0x2e:
      l.opcode = REEMOTION_VU_IBLEZ;
      break;
    case 0x2f:
      l.opcode = REEMOTION_VU_IBGEZ;
      break;
    }
    // A VI encoding can be in range yet forbidden by this control's fixed
    // fields. Decode does not validate the eventual computed MicroMem PC.
    if ((major == 0x20 && (is || it)) || (major == 0x21 && is) ||
        ((major == 0x24 || major == 0x25) && l.immediate) ||
        (major == 0x24 && it) || (major >= 0x2c && it))
      return fail(VuDecodeErrorKind::reserved_encoding,
                  "VU control fixed fields invalid");
  } else if (major == 4 || major == 5) {
    l.opcode = major == 4 ? REEMOTION_VU_ILW : REEMOTION_VU_ISW;
    l.destination = l.target;
    l.immediate =
        static_cast<std::int32_t>(lo & 0x7ff) - ((lo & 0x400) ? 2048 : 0);
    if (!vi(l.source) || !vi(l.destination))
      return fail(VuDecodeErrorKind::reserved_encoding,
                  "VU integer memory operands must be VI00..VI15");
    // ILW's multi-lane mask is architecturally undefined. Keep its encoding
    // for inspection; execution validates the selected profile before effects.
  } else if (major == 8 || major == 9) {
    // Immediate integer add/subtract use split unsigned imm15, not imm5.
    l.opcode = major == 8 ? REEMOTION_VU_IADDIU : REEMOTION_VU_ISUBIU;
    l.destination = l.target;
    l.immediate =
        static_cast<std::int32_t>((lo & 0x7ff) | ((lo >> 10) & 0x7800));
    if (!vi(l.source) || !vi(l.destination))
      return fail(VuDecodeErrorKind::reserved_encoding,
                  "VU integer register out of range");
  } else if (major >= 0x10 && major <= 0x1c && major != 0x19) {
    const unsigned is = l.source, it = l.target;
    l = {};
    l.component = REEMOTION_VU_COMPONENT_VECTOR;
    if (major <= 0x13) {
      // Clip tests always write VI01. Bit24 is fixed, unlike imm24 bits23:0.
      if (lo & (1u << 24))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU clip flag operation has nonzero bit24");
      l.opcode = major == 0x10   ? REEMOTION_VU_FCEQ
                 : major == 0x11 ? REEMOTION_VU_FCSET
                 : major == 0x12 ? REEMOTION_VU_FCAND
                                 : REEMOTION_VU_FCOR;
      l.destination = major == 0x11 ? 0 : 1;
      l.immediate = lo & 0xffffff;
    } else if (major <= 0x17) {
      if ((lo & 0x01c0f800u) || !vi(it) || (major == 0x15 && (it || (lo & 63))))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU status flag operation fixed fields invalid");
      l.opcode = major == 0x14   ? REEMOTION_VU_FSEQ
                 : major == 0x15 ? REEMOTION_VU_FSSET
                 : major == 0x16 ? REEMOTION_VU_FSAND
                                 : REEMOTION_VU_FSOR;
      l.destination = it;
      l.immediate = (lo & 0x7ff) | ((lo >> 10) & 0x800);
    } else {
      if ((lo & 0x01e007ffu) || !vi(it) || !vi(is) || (major == 0x1c && is))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU MAC/clip flag operation fixed fields invalid");
      l.opcode = major == 0x18   ? REEMOTION_VU_FMEQ
                 : major == 0x1a ? REEMOTION_VU_FMAND
                 : major == 0x1b ? REEMOTION_VU_FMOR
                                 : REEMOTION_VU_FCGET;
      l.destination = it;
      l.source = is;
    }
  } else if (major == 0x40) {
    const auto special = lo & 0x7ff;
    if (special == 0x6fc) {
      if (l.mask || l.target || !vi(l.source))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU XGKICK fixed fields invalid");
      l.opcode = REEMOTION_VU_XGKICK;
      l.destination = 0;
    } else if (special == 0x6bc || special == 0x6bd) {
      if (l.mask || l.source || !vi(l.target))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU XTOP/XITOP fixed fields or VI register invalid");
      l.opcode = special == 0x6bc ? REEMOTION_VU_XTOP : REEMOTION_VU_XITOP;
      l.destination = l.target;
      l.target = 0;
    } else if (special >= 0x43c && special <= 0x43f) {
      l.opcode = special == 0x43c   ? REEMOTION_VU_RNEXT
                 : special == 0x43d ? REEMOTION_VU_RGET
                 : special == 0x43e ? REEMOTION_VU_RINIT
                                    : REEMOTION_VU_RXOR;
      l.immediate = 0;
      if (special <= 0x43d) {
        if (l.source)
          return fail(VuDecodeErrorKind::reserved_encoding,
                      "VU RGET/RNEXT source field must be zero");
        l.destination = l.target;
      } else {
        if (l.target || (lo & (3u << 23)))
          return fail(VuDecodeErrorKind::reserved_encoding,
                      "VU RINIT/RXOR fixed fields invalid");
        l.destination = l.mask = 0;
        l.component = (lo >> 21) & 3;
      }
      l.target = 0;
    } else if (special >= 0x3bc && special <= 0x3bf) {
      l.opcode = special == 0x3bc   ? REEMOTION_VU_DIV
                 : special == 0x3bd ? REEMOTION_VU_SQRT
                 : special == 0x3be ? REEMOTION_VU_RSQRT
                                    : REEMOTION_VU_WAITQ;
      // fsf/ftf occupy mask-position bits, not a lane write mask. Retain both
      // selectors independently; SQRT's unused source and WAITQ fields are
      // fixed.
      l.destination = l.mask = 0;
      l.component = (lo >> 21) & 3;
      l.immediate = (lo >> 23) & 3;
      if ((special == 0x3bd && (l.source || l.component)) ||
          (special == 0x3bf && lo != 0x800003bf))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU FDIV fixed fields invalid");
    } else if (special >= 0x37c && special <= 0x37f) {
      l.opcode = special == 0x37c   ? REEMOTION_VU_LQI
                 : special == 0x37d ? REEMOTION_VU_SQI
                 : special == 0x37e ? REEMOTION_VU_LQD
                                    : REEMOTION_VU_SQD;
      const bool store = special & 1;
      l.destination = store ? l.source : l.target;
      l.source = store ? l.target : l.source;
      if (!vi(l.source))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU updating-memory base must be VI00..VI15");
    } else if (special == 0x3fe || special == 0x3ff) {
      l.opcode = special == 0x3fe ? REEMOTION_VU_ILWR : REEMOTION_VU_ISWR;
      l.destination = l.target;
      if (!vi(l.source) || !vi(l.destination))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU integer memory operands must be VI00..VI15");
    } else if (special == 0x33c || special == 0x33d || special == 0x3fd) {
      l.opcode = special == 0x33c   ? REEMOTION_VU_MOVE
                 : special == 0x33d ? REEMOTION_VU_MR32
                                    : REEMOTION_VU_MFIR;
      l.destination = l.target;
      if (l.opcode == REEMOTION_VU_MFIR && !vi(l.source))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU MFIR source must be VI00..VI15");
      if (lo == 0x8000033c)
        // The encoding is MOVE with no lanes; normalize it to lower NOP.
        l = {}; // canonical lower NOP
    } else if (special == 0x3fc) {
      // MTIR selects one VF component, not a four-lane destination mask. The
      // other two mask-position bits are reserved rather than ignored.
      l.opcode = REEMOTION_VU_MTIR;
      l.destination = l.target;
      l.component = (lo >> 21) & 3;
      if ((lo & (3u << 23)) || !vi(l.destination))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU MTIR fixed fields or integer register invalid");
    } else {
      switch (lo & 63) {
      case 0x30:
        l.opcode = REEMOTION_VU_IADD;
        break;
      case 0x31:
        l.opcode = REEMOTION_VU_ISUB;
        break;
      case 0x32:
        // Bits10:6 encode signed imm5 here; they are not a VI destination.
        // Keep the signed value while execution applies 16-bit write wrapping.
        l.opcode = REEMOTION_VU_IADDI;
        l.destination = l.target;
        l.immediate =
            static_cast<int>((lo >> 6) & 31) - ((lo & 0x400) ? 32 : 0);
        break;
      case 0x34:
        l.opcode = REEMOTION_VU_IAND;
        break;
      case 0x35:
        l.opcode = REEMOTION_VU_IOR;
        break;
      default:
        return fail(VuDecodeErrorKind::unsupported_encoding,
                    "Unsupported VU lower instruction");
      }
      if (l.mask || !vi(l.source) || !vi(l.destination) ||
          (l.opcode != REEMOTION_VU_IADDI && !vi(l.target)))
        return fail(VuDecodeErrorKind::reserved_encoding,
                    "VU integer instruction fixed fields or registers invalid");
    }
  } else
    return fail(VuDecodeErrorKind::unsupported_encoding,
                "Unsupported VU lower instruction");
  return p;
}
Result<VuPair, VuDecodeError> decode_vu_pair(std::span<const std::byte> bytes,
                                             std::uint32_t pc) {
  if (bytes.size() < 8)
    return failure(VuDecodeError{VuDecodeErrorKind::insufficient_input, pc,
                                 "VU pair requires eight bytes"});
  std::uint32_t lo = 0, hi = 0;
  // MicroMem stores lower first and upper second, both little-endian. Do not
  // use a native u64 cast: caller buffers need not have host alignment.
  for (unsigned i = 0; i < 4; ++i) {
    lo |= std::to_integer<std::uint32_t>(bytes[i]) << (i * 8);
    hi |= std::to_integer<std::uint32_t>(bytes[i + 4]) << (i * 8);
  }
  return decode_vu_pair(lo, hi, pc);
}
std::string format_vu_pair(const VuPair &p) {
  // Print a decoded pair, not a standalone program. Control bits are retained
  // for inspection; neither formatting nor decoding proves profile support.
  static constexpr const char *names[] = {
      "nop",    "add",    "sub",   "mul",   "mula",  "madda", "madd",
      "lq",     "sq",     "move",  "mr32",  "mfir",  "mtir",  "iadd",
      "iaddi",  "iaddiu", "isub",  "iand",  "ior",   "b",     "bal",
      "ibeq",   "ibne",   "ibltz", "ibgtz", "iblez", "ibgez", "jr",
      "jalr",   "adda",   "suba",  "msub",  "msuba", "loi",   "isubiu",
      "ilw",    "isw",    "ilwr",  "iswr",  "lqi",   "sqi",   "lqd",
      "sqd",    "abs",    "max",   "mini",  "ftoi",  "itof",  "opmula",
      "opmsub", "div",    "sqrt",  "rsqrt", "waitq", "clip",  "fcand",
      "fceq",   "fcor",   "fcget", "fcset", "fmand", "fmeq",  "fmor",
      "fsand",  "fseq",   "fsor",  "fsset", "rget",  "rnext", "rinit",
      "rxor",   "xtop",   "xitop", "xgkick"};
  auto format = [&](const ReEmotionVuOperationV1 &o) {
    std::ostringstream out;
    out << names[o.opcode];
    if (o.opcode == REEMOTION_VU_NOP)
      return out.str();
    if (o.opcode == REEMOTION_VU_XTOP || o.opcode == REEMOTION_VU_XITOP) {
      out << " vi" << o.destination;
      return out.str();
    }
    if (o.opcode == REEMOTION_VU_XGKICK) {
      out << " vi" << o.source;
      return out.str();
    }
    if (o.opcode == REEMOTION_VU_CLIP) {
      out << "w.xyz vf" << o.source << ", vf" << o.target << ".w";
      return out.str();
    }
    if (o.opcode == REEMOTION_VU_RINIT || o.opcode == REEMOTION_VU_RXOR) {
      out << " r, vf" << o.source << '.' << "xyzw"[o.component];
      return out.str();
    }
    if (o.opcode == REEMOTION_VU_RGET || o.opcode == REEMOTION_VU_RNEXT) {
      out << '.';
      for (unsigned c = 0; c < 4; ++c)
        if (o.mask & (8u >> c))
          out << "xyzw"[c];
      out << " vf" << o.destination << ", r";
      return out.str();
    }
    if (o.opcode >= REEMOTION_VU_FCAND && o.opcode <= REEMOTION_VU_FSSET) {
      if (o.opcode != REEMOTION_VU_FCSET && o.opcode != REEMOTION_VU_FSSET)
        out << " vi" << o.destination;
      if (o.opcode == REEMOTION_VU_FCGET)
        return out.str();
      out << ((o.opcode == REEMOTION_VU_FCSET || o.opcode == REEMOTION_VU_FSSET)
                  ? " "
                  : ", ");
      if (o.opcode >= REEMOTION_VU_FMAND && o.opcode <= REEMOTION_VU_FMOR)
        out << "vi" << o.source;
      else
        out << "0x" << std::hex << static_cast<std::uint32_t>(o.immediate);
      return out.str();
    }
    if (o.opcode >= REEMOTION_VU_DIV && o.opcode <= REEMOTION_VU_WAITQ) {
      if (o.opcode != REEMOTION_VU_WAITQ) {
        out << " q, ";
        if (o.opcode != REEMOTION_VU_SQRT)
          out << "vf" << o.source << '.' << "xyzw"[o.component] << ", ";
        out << "vf" << o.target << '.' << "xyzw"[o.immediate];
      }
      return out.str();
    }
    const bool fmac =
        (o.opcode >= REEMOTION_VU_ADD && o.opcode <= REEMOTION_VU_MADD) ||
        (o.opcode >= REEMOTION_VU_ADDA && o.opcode <= REEMOTION_VU_MSUBA) ||
        o.opcode == REEMOTION_VU_MAX || o.opcode == REEMOTION_VU_MINI;
    const bool unary = o.opcode == REEMOTION_VU_ABS ||
                       o.opcode == REEMOTION_VU_FTOI ||
                       o.opcode == REEMOTION_VU_ITOF;
    const bool outer =
        o.opcode == REEMOTION_VU_OPMULA || o.opcode == REEMOTION_VU_OPMSUB;
    const bool acc =
        o.opcode == REEMOTION_VU_MULA || o.opcode == REEMOTION_VU_MADDA ||
        o.opcode == REEMOTION_VU_ADDA || o.opcode == REEMOTION_VU_SUBA ||
        o.opcode == REEMOTION_VU_MSUBA || o.opcode == REEMOTION_VU_OPMULA;
    if (o.opcode == REEMOTION_VU_LOI) {
      out << " 0x" << std::hex << std::setfill('0') << std::setw(8)
          << static_cast<std::uint32_t>(o.immediate);
      return out.str();
    }
    if (fmac && o.component < 4)
      out << "xyzw"[o.component];
    if (fmac && o.component == REEMOTION_VU_COMPONENT_I)
      out << 'i';
    if (fmac && o.component == REEMOTION_VU_COMPONENT_Q)
      out << 'q';
    if (o.opcode == REEMOTION_VU_FTOI || o.opcode == REEMOTION_VU_ITOF)
      out << o.immediate;
    if (fmac || unary || outer || o.opcode <= REEMOTION_VU_MFIR ||
        (o.opcode >= REEMOTION_VU_ILW && o.opcode <= REEMOTION_VU_SQD)) {
      out << '.';
      for (unsigned i = 0; i < 4; ++i)
        if (o.mask & (8u >> i))
          out << "xyzw"[i];
    }
    if (unary) {
      out << " vf" << o.destination << ", vf" << o.source;
    } else if (fmac || outer) {
      out << ' ';
      if (acc)
        out << "acc";
      else
        out << "vf" << o.destination;
      out << ", vf" << o.source;
      if (o.component == REEMOTION_VU_COMPONENT_I)
        out << ", i";
      else if (o.component == REEMOTION_VU_COMPONENT_Q)
        out << ", q";
      else
        out << ", vf" << o.target;
    } else if (o.opcode >= REEMOTION_VU_LQI && o.opcode <= REEMOTION_VU_SQD) {
      out << " vf" << o.destination << ", (";
      if (o.opcode == REEMOTION_VU_LQD || o.opcode == REEMOTION_VU_SQD)
        out << "--";
      out << "vi" << o.source;
      if (o.opcode == REEMOTION_VU_LQI || o.opcode == REEMOTION_VU_SQI)
        out << "++";
      out << ')';
    } else if (o.opcode >= REEMOTION_VU_ILW && o.opcode <= REEMOTION_VU_ISWR) {
      out << " vi" << o.destination << ", ";
      if (o.opcode == REEMOTION_VU_ILW || o.opcode == REEMOTION_VU_ISW)
        out << o.immediate;
      out << "(vi" << o.source << ')';
    } else if (o.opcode == REEMOTION_VU_LQ || o.opcode == REEMOTION_VU_SQ)
      out << " vf" << o.destination << ", " << o.immediate << "(vi" << o.source
          << ')';
    else if (o.opcode == REEMOTION_VU_MTIR)
      out << " vi" << o.destination << ", vf" << o.source << '.'
          << "xyzw"[o.component];
    else if (o.opcode <= REEMOTION_VU_MFIR)
      out << " vf" << o.destination << ", "
          << (o.opcode == REEMOTION_VU_MFIR ? "vi" : "vf") << o.source;
    else if (o.opcode >= REEMOTION_VU_B && o.opcode <= REEMOTION_VU_JALR) {
      if (o.opcode == REEMOTION_VU_BAL || o.opcode == REEMOTION_VU_JALR)
        out << " vi" << o.destination << ',';
      if (o.opcode != REEMOTION_VU_B && o.opcode != REEMOTION_VU_BAL)
        out << " vi" << o.source;
      if (o.opcode == REEMOTION_VU_IBEQ || o.opcode == REEMOTION_VU_IBNE)
        out << ", vi" << o.target;
      if (o.opcode != REEMOTION_VU_JR && o.opcode != REEMOTION_VU_JALR)
        out << " 0x" << std::hex
            << static_cast<std::uint32_t>(p.micro_pc + 8 + o.immediate * 8);
    } else {
      out << " vi" << o.destination << ", vi" << o.source << ", ";
      if (o.opcode == REEMOTION_VU_IADDI || o.opcode == REEMOTION_VU_IADDIU ||
          o.opcode == REEMOTION_VU_ISUBIU)
        out << o.immediate;
      else
        out << "vi" << o.target;
    }
    return out.str();
  };
  return format(p.upper) + (p.controls & 16 ? " [I]" : "") +
         (p.end() ? " [E]" : "") + " | " + format(p.lower);
}
} // namespace reemotion::ps2
