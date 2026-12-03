#include "reemotion/ir/iop_ir.hpp"
#include "reemotion/ps2/irx.hpp"
#include <algorithm>
#include <cstring>
#include <iomanip>
#include <sstream>
namespace reemotion::iop {
namespace {
constexpr std::size_t limit = 2 * 1024 * 1024;
std::uint32_t get(std::span<const std::byte> b, std::size_t p) {
  std::uint32_t v = 0;
  for (unsigned i = 0; i < 4; ++i)
    v |= std::to_integer<std::uint32_t>(b[p + i]) << (8 * i);
  return v;
}
void put(std::vector<std::byte> &b, std::uint32_t v) {
  for (unsigned i = 0; i < 4; ++i)
    b.push_back(std::byte(v >> (8 * i)));
}
bool range(std::span<const std::byte> b, std::size_t p, std::size_t n) {
  return p <= b.size() && n <= b.size() - p;
}
bool delayed(Opcode o) {
  return o == Opcode::beq || o == Opcode::bne || o == Opcode::jump ||
         o == Opcode::jal || o == Opcode::jr || o == Opcode::jalr;
}
} // namespace
Result<Instruction, Error> decode(std::uint32_t w, std::uint32_t pc) {
  if (pc & 3)
    return failure(Error{pc, "Unaligned IOP PC"});
  if (w == 0x41e00000)
    return failure(Error{pc, "IOP import tables are unsupported"});
  Instruction d{
      pc, w, {}, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, w & 0xffff, 0};
  const auto op = w >> 26, fn = w & 63, sa = (w >> 6) & 31;
  if (!op) {
    switch (fn) {
    case 0:
    case 2:
    case 3:
      if (d.rs)
        return failure(Error{pc, "Reserved IOP shift encoding"});
      d.opcode = fn == 0 ? Opcode::sll : fn == 2 ? Opcode::srl : Opcode::sra;
      d.immediate = sa;
      break;
    case 8:
    case 9:
      if (d.rt || sa || (fn == 8 && d.rd))
        return failure(Error{pc, "Reserved IOP jump encoding"});
      d.opcode = fn == 8 ? Opcode::jr : Opcode::jalr;
      break;
    case 0x21:
    case 0x23:
    case 0x24:
    case 0x25:
    case 0x26:
    case 0x2a:
    case 0x2b:
      if (sa)
        return failure(Error{pc, "Reserved IOP ALU encoding"});
      d.opcode = fn == 0x21   ? Opcode::addu
                 : fn == 0x23 ? Opcode::subu
                 : fn == 0x24 ? Opcode::bit_and
                 : fn == 0x25 ? Opcode::bit_or
                 : fn == 0x26 ? Opcode::bit_xor
                 : fn == 0x2a ? Opcode::slt
                              : Opcode::sltu;
      break;
    default:
      return failure(Error{pc, "Unsupported IOP SPECIAL encoding"});
    }
  } else
    switch (op) {
    case 2:
    case 3:
      d.opcode = op == 2 ? Opcode::jump : Opcode::jal;
      d.target = ((pc + 4) & 0xf0000000) | ((w & 0x3ffffff) << 2);
      break;
    case 4:
    case 5:
      d.opcode = op == 4 ? Opcode::beq : Opcode::bne;
      d.target =
          pc + 4 +
          static_cast<std::uint32_t>(
              static_cast<std::int32_t>(static_cast<std::int16_t>(w)) * 4);
      break;
    case 9:
      d.opcode = Opcode::addiu;
      break;
    case 12:
      d.opcode = Opcode::andi;
      break;
    case 13:
      d.opcode = Opcode::ori;
      break;
    case 15:
      if (d.rs)
        return failure(Error{pc, "Reserved IOP LUI encoding"});
      d.opcode = Opcode::lui;
      break;
    case 35:
      d.opcode = Opcode::lw;
      break;
    case 43:
      d.opcode = Opcode::sw;
      break;
    default:
      return failure(Error{pc, "Unsupported IOP encoding"});
    }
  return d;
}
Result<void, Error> verify(const Module &m) {
  if (!m.source.empty()) {
    auto rebuilt = read_irx(m.source);
    if (!rebuilt)
      return failure(rebuilt.error());
    if (!m.id || rebuilt->entry != m.entry || rebuilt->image != m.image ||
        rebuilt->regions.size() != m.regions.size() ||
        rebuilt->instructions.size() != m.instructions.size())
      return failure(Error{0, "IOP module disagrees with its owned IRX"});
    for (std::size_t n = 0; n < m.regions.size(); ++n) {
      const auto &a = m.regions[n], &b = rebuilt->regions[n];
      if (a.address != b.address || a.initialized != b.initialized ||
          a.memory != b.memory || a.flags != b.flags || a.offset != b.offset)
        return failure(Error{a.address, "IOP region disagrees with its IRX"});
    }
    for (std::size_t n = 0; n < m.instructions.size(); ++n) {
      const auto &a = m.instructions[n], &b = rebuilt->instructions[n];
      if (a.pc != b.pc || a.word != b.word || a.opcode != b.opcode ||
          a.rs != b.rs || a.rt != b.rt || a.rd != b.rd ||
          a.immediate != b.immediate || a.target != b.target)
        return failure(Error{a.pc, "IOP instruction disagrees with its IRX"});
    }
    return {};
  }
  if (!m.id || m.image.size() > limit || m.regions.empty() ||
      m.regions.size() > 64 || m.instructions.empty() ||
      m.instructions.size() > limit / 4 || (m.entry & 3))
    return failure(Error{0, "Invalid IOP module bounds or entry"});
  std::uint32_t previous_end = 0;
  std::size_t expected_instructions = 0;
  bool has_entry = false;
  for (const auto &r : m.regions) {
    if (r.address < previous_end || r.address > limit ||
        r.memory > limit - r.address || r.initialized > r.memory ||
        !range(m.image, r.offset, r.initialized) || (r.flags & ~7u) ||
        !(r.flags & 4))
      return failure(Error{r.address, "Invalid IOP initialization region"});
    if (r.flags & 1) {
      if ((r.address & 3) || (r.initialized & 3))
        return failure(Error{r.address, "Partial IOP executable region"});
      expected_instructions += r.initialized / 4;
    }
    previous_end = r.address + r.memory;
  }
  std::uint32_t previous = 0;
  for (std::size_t n = 0; n < m.instructions.size(); ++n) {
    const auto &i = m.instructions[n];
    if ((n && i.pc <= previous) || (i.pc & 3))
      return failure(Error{i.pc, "Unordered IOP instructions"});
    auto d = decode(i.word, i.pc);
    if (!d)
      return failure(d.error());
    if (d->opcode != i.opcode || d->rs != i.rs || d->rt != i.rt ||
        d->rd != i.rd || d->immediate != i.immediate || d->target != i.target)
      return failure(Error{i.pc, "IOP operands disagree with source encoding"});
    bool backed = false;
    for (const auto &r : m.regions)
      if ((r.flags & 1) && i.pc >= r.address &&
          i.pc - r.address <= r.initialized &&
          4 <= r.initialized - (i.pc - r.address))
        backed = get(m.image, r.offset + i.pc - r.address) == i.word;
    if (!backed)
      return failure(
          Error{i.pc, "IOP instruction lacks executable source bytes"});
    if (delayed(i.opcode) && (n + 1 == m.instructions.size() ||
                              m.instructions[n + 1].pc != i.pc + 4 ||
                              delayed(m.instructions[n + 1].opcode)))
      return failure(Error{i.pc, "Missing or restricted IOP delay slot"});
    has_entry |= i.pc == m.entry;
    previous = i.pc;
  }
  if (!has_entry || expected_instructions != m.instructions.size())
    return failure(
        Error{m.entry, "IOP entry or executable coverage is incomplete"});
  return {};
}
Result<Module, Error> read_irx(std::span<const std::byte> b) {
  auto irx = parse_irx(b);
  if (!irx)
    return failure(Error{0, irx.error().message});
  Module result;
  result.entry = irx->entry;
  result.source.assign(b.begin(), b.end());
  for (const auto &segment : irx->segments) {
    Region region{segment.address, static_cast<unsigned>(segment.bytes.size()),
                  segment.memory,
                  4u | ((segment.flags & 4) ? 1u : 0u) |
                      ((segment.flags & 1) ? 2u : 0u),
                  static_cast<unsigned>(result.image.size())};
    result.image.insert(result.image.end(), segment.bytes.begin(),
                        segment.bytes.end());
    result.regions.push_back(region);
    if (!(region.flags & 1))
      continue;
    if ((region.address & 3) || (region.initialized & 3))
      return failure(Error{region.address, "Partial IOP executable word"});
    for (unsigned at = 0; at < region.initialized; at += 4) {
      const auto word = get(segment.bytes, at), pc = region.address + at;
      auto decoded = decode(word, pc);
      result.instructions.push_back(
          decoded ? *decoded : Instruction{pc, word, Opcode::raw});
    }
  }
  std::sort(result.regions.begin(), result.regions.end(),
            [](const auto &a, const auto &b) { return a.address < b.address; });
  std::sort(result.instructions.begin(), result.instructions.end(),
            [](const auto &a, const auto &b) { return a.pc < b.pc; });
  return result;
}
Result<std::vector<std::byte>, Error> encode_image(const Module &m) {
  auto ok = verify(m);
  if (!ok)
    return failure(ok.error());
  std::vector<std::byte> b;
  if (!m.source.empty()) {
    for (auto v : {0x49504f49u, 2u, m.id, m.entry,
                   static_cast<unsigned>(m.source.size())})
      put(b, v);
    b.insert(b.end(), m.source.begin(), m.source.end());
    return b;
  }
  for (auto v :
       {0x49504f49u, 1u, m.id, m.entry, static_cast<unsigned>(m.regions.size()),
        static_cast<unsigned>(m.image.size())})
    put(b, v);
  for (auto &r : m.regions)
    for (auto v : {r.address, r.initialized, r.memory, r.flags, r.offset})
      put(b, v);
  b.insert(b.end(), m.image.begin(), m.image.end());
  return b;
}
Result<Module, Error> parse_image(std::span<const std::byte> b) {
  if (range(b, 0, 20) && get(b, 0) == 0x49504f49 && get(b, 4) == 2) {
    if (get(b, 16) != b.size() - 20 || !get(b, 8))
      return failure(Error{16, "Invalid relocatable IOP image extent"});
    auto m = read_irx(b.subspan(20));
    if (!m)
      return failure(m.error());
    m->id = get(b, 8);
    if (m->entry != get(b, 12))
      return failure(Error{12, "IOP image entry disagrees with IRX"});
    return m;
  }
  if (!range(b, 0, 24) || get(b, 0) != 0x49504f49 || get(b, 4) != 1 ||
      b.size() > limit + 1304)
    return failure(Error{0, "Invalid IOP image layout1"});
  const auto count = get(b, 16), size = get(b, 20);
  if (!count || count > 64 || size > limit ||
      b.size() != 24 + count * 20 + size)
    return failure(Error{16, "Invalid IOP image ranges"});
  Module m;
  m.id = get(b, 8);
  m.entry = get(b, 12);
  m.image.assign(b.begin() + 24 + count * 20, b.end());
  for (unsigned j = 0; j < count; ++j) {
    auto p = 24 + j * 20;
    Region r{get(b, p), get(b, p + 4), get(b, p + 8), get(b, p + 12),
             get(b, p + 16)};
    if (r.address > limit || r.memory > limit - r.address ||
        r.initialized > r.memory || !range(m.image, r.offset, r.initialized))
      return failure(Error{p, "Invalid IOP image region"});
    m.regions.push_back(r);
    if (r.flags & 1) {
      if ((r.address & 3) || (r.initialized & 3))
        return failure(Error{p, "Partial IOP image code"});
      for (unsigned at = 0; at < r.initialized; at += 4) {
        auto d = decode(get(m.image, r.offset + at), r.address + at);
        if (!d)
          return failure(d.error());
        m.instructions.push_back(*d);
      }
    }
  }
  std::sort(m.instructions.begin(), m.instructions.end(),
            [](auto &a, auto &b) { return a.pc < b.pc; });
  auto ok = verify(m);
  if (!ok)
    return failure(ok.error());
  return m;
}
Result<std::vector<std::byte>, Error> serialize(const Module &m) {
  auto result = encode_image(m);
  if (!result)
    return failure(result.error());
  // Offline IR has its own envelope; it never appears in a product container.
  std::vector<std::byte> b;
  put(b, 0x52494f49);
  put(b, 1);
  put(b, m.instructions.size());
  b.insert(b.end(), result->begin(), result->end());
  for (const auto &i : m.instructions) {
    put(b, i.pc);
    put(b, i.word);
    put(b, static_cast<unsigned>(i.opcode));
  }
  return b;
}
Result<Module, Error> parse(std::span<const std::byte> b) {
  if (!range(b, 0, 36) || get(b, 0) != 0x52494f49 || get(b, 4) != 1 ||
      get(b, 8) > limit / 4)
    return failure(Error{0, "Invalid offline IOP IR envelope"});
  const auto n = get(b, 8);
  if (n * 12 > b.size() - 12)
    return failure(Error{8, "Truncated IOP IR instructions"});
  auto m = parse_image(b.subspan(12, b.size() - 12 - n * 12));
  if (!m)
    return failure(m.error());
  if (m->instructions.size() != n)
    return failure(Error{8, "IOP IR instruction count mismatch"});
  auto p = b.size() - n * 12;
  for (const auto &i : m->instructions) {
    if (get(b, p) != i.pc || get(b, p + 4) != i.word ||
        get(b, p + 8) != static_cast<unsigned>(i.opcode))
      return failure(Error{p, "IOP IR records disagree with owned image"});
    p += 12;
  }
  return m;
}
std::string format(const Module &m) {
  std::ostringstream s;
  s << "iop.module " << m.id << " entry 0x" << std::hex << m.entry << "\n";
  for (const auto &i : m.instructions)
    s << "  0x" << std::setw(8) << std::setfill('0') << i.pc << " word 0x"
      << std::setw(8) << i.word << " opcode 0x"
      << static_cast<unsigned>(i.opcode) << std::dec << " rs=r" << i.rs
      << " rt=r" << i.rt << " rd=r" << i.rd << " imm=" << i.immediate
      << std::hex << "\n";
  return s.str();
}
} // namespace reemotion::iop
