#include "reemotion/aot/host_linker.hpp"
#include "reemotion/ir/iop_ir.hpp"
#include "reemotion/ps2/vu_block.hpp"
#include "reemotion/runtime/guest_image.hpp"
#include "reemotion/runtime/imports.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/StringSet.h>
#include <map>
#include <set>
namespace reemotion::aot {
namespace {
using Bytes = std::vector<std::byte>;
llvm::StringSet<> make_name_set(unsigned capacity) {
  llvm::StringSet<> names;
  // LLVM 21 StringSet has no reserve/size constructor; initialize its public
  // StringMap base with the validated upper bound before inserting names.
  static_cast<llvm::StringMap<std::nullopt_t> &>(names) =
      llvm::StringMap<std::nullopt_t>(capacity);
  return names;
}
constexpr std::uint64_t page = 4096;
struct Section {
  std::string name;
  std::uint32_t type{};
  std::uint64_t flags{}, offset{}, size{}, alignment{}, stride{};
  std::uint32_t link{}, info{};
  std::uint64_t address{};
  std::uint16_t output{};
};
struct Symbol {
  std::string name;
  std::uint8_t info{}, other{};
  std::uint16_t section{};
  std::uint64_t value{}, size{};
};
struct Relocation {
  // offset is relative to the target section; where points to the input RELA
  // record for diagnostics. Neither is the final relocated package address.
  std::uint32_t section{}, type{}, symbol{};
  std::uint64_t offset{}, where{};
  std::int64_t addend{};
};
struct Import {
  const runtime::ImportContract *contract;
  std::uint32_t name{};
  std::uint64_t slot{}, thunk{};
};
class Linker {
  // Parsing borrows input for this synchronous call. The result owns its bytes;
  // no section span, symbol pointer or eventual process address escapes.
  std::span<const std::byte> input;
  LinkError error{LinkErrorKind::malformed, 0, {}, {}};
  std::vector<Section> sections, output;
  std::vector<Symbol> symbols;
  std::vector<Relocation> relocations;
  std::map<std::uint32_t, std::uint64_t> got;
  // Calls and GOT references share one binding per input symbol. Ordered maps
  // also make the final slot/thunk order independent of hash seeds.
  std::map<std::uint32_t, Import> imports;
  std::vector<std::pair<std::uint64_t, std::uint64_t>> fixups;
  runtime::GuestImage guest;
  Bytes bytes;
  std::uint32_t entry_symbol{}, guest_section{};
  std::uint32_t entry_signature{};
  struct VuRecord {
    std::uint32_t pc, crc, symbol;
    Bytes source;
    std::uint64_t source_offset{};
    std::uint32_t unit{};
  };
  std::vector<VuRecord> vu;
  unsigned vu_section{};
  struct EeRecord {
    uint32_t image, pc, stage, crc, symbol, count;
    uint32_t format;
    uint64_t source;
  };
  std::vector<EeRecord> ee;
  unsigned ee_section{};
  struct IopRecord {
    std::uint32_t id, entry, symbol;
    Bytes image;
    std::uint64_t address{};
  };
  std::vector<IopRecord> iop;
  unsigned iop_section{};
  std::uint64_t cursor = page, copied_names = 0;
  bool fail(LinkErrorKind kind, std::uint64_t offset, std::string message,
            std::string symbol = {}) {
    error = {kind, offset, std::move(symbol), std::move(message)};
    return false;
  }
  bool range(std::uint64_t offset, std::uint64_t size) const {
    return offset <= input.size() && size <= input.size() - offset;
  }
  std::uint64_t read(std::uint64_t p, unsigned width) const {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i)
      value |= std::uint64_t(std::to_integer<unsigned char>(input[p + i]))
               << (8 * i);
    return value;
  }
  bool string(const Section &table, std::uint64_t offset, std::string &value) {
    // Many symbols may share one long source string. Bound total copied names,
    // not just input size, to prevent metadata amplification on hostile
    // objects.
    if (offset >= table.size)
      return fail(LinkErrorKind::bounds, table.offset,
                  "String offset outside table");
    const auto start = table.offset + offset;
    const auto remaining = table.size - offset;
    const auto budget = max_host_file_bytes - copied_names;
    const auto search_bytes = std::min<std::uint64_t>(remaining, budget);
    const auto *first = reinterpret_cast<const char *>(input.data() + start);
    const auto *terminator =
        static_cast<const char *>(std::memchr(first, 0, search_bytes));
    if (!terminator)
      return fail(search_bytes < remaining ? LinkErrorKind::resource_limit
                                           : LinkErrorKind::malformed,
                  start,
                  search_bytes < remaining ? "Copied names exceed 256 MiB"
                                           : "Unterminated string");
    copied_names += static_cast<std::uint64_t>(terminator - first) + 1;
    value.assign(first, terminator);
    return true;
  }
  void put(std::uint64_t p, std::uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i)
      bytes[p + i] = std::byte((value >> (8 * i)) & 255);
  }
  static bool power(std::uint64_t n) { return n && !(n & (n - 1)); }
  bool align(std::uint64_t n) {
    if (!power(n) || n > max_host_file_bytes ||
        cursor > max_host_file_bytes - (n - 1))
      return fail(LinkErrorKind::resource_limit, cursor,
                  "Invalid or excessive layout alignment");
    cursor = (cursor + n - 1) & ~(n - 1);
    return true;
  }
  bool place(Section section) {
    // This container chooses identical file offsets and relative virtual
    // addresses for placed sections. Never persist the eventual mmap base.
    if (!align(std::max<std::uint64_t>(section.alignment, 1)))
      return false;
    if (section.size > max_host_file_bytes - cursor)
      return fail(LinkErrorKind::resource_limit, cursor,
                  "Package exceeds 256 MiB");
    section.address = section.offset = cursor;
    cursor += section.size;
    output.push_back(std::move(section));
    return true;
  }
  bool parse() {
    // Validate the complete single-object graph before assigning addresses.
    // This is a constrained package linker, not a general system ELF linker.
    if (input.size() > max_host_file_bytes)
      return fail(LinkErrorKind::resource_limit, 0, "Object exceeds 256 MiB");
    if (!range(0, 64))
      return fail(LinkErrorKind::bounds, 0, "Truncated ELF64 header");
    if (read(0, 4) != 0x464c457f)
      return fail(LinkErrorKind::malformed, 0, "Not an ELF object");
    if (read(4, 1) != 2 || read(5, 1) != 1 || read(6, 1) != 1 ||
        read(16, 2) != 1 || read(18, 2) != 62 || read(20, 4) != 1)
      return fail(LinkErrorKind::unsupported, 4,
                  "Requires little-endian x86_64 ELF64 ET_REL version1");
    if (read(7, 1) != 0 || read(8, 1) != 0 || read(24, 8) || read(32, 8) ||
        read(48, 4) || read(52, 2) != 64 || read(54, 2) || read(56, 2) ||
        read(58, 2) != 64)
      return fail(LinkErrorKind::unsupported, 24,
                  "Unsupported object header fields");
    for (unsigned i = 9; i < 16; ++i)
      if (read(i, 1))
        return fail(LinkErrorKind::malformed, i,
                    "Nonzero ELF identification padding");
    const auto table = read(40, 8), count = read(60, 2), names = read(62, 2);
    if (!count || count >= 0xff00 || !names || names >= count || table < 64 ||
        table % 8 || !range(table, count * 64))
      return fail(
          LinkErrorKind::bounds, 40,
          "Invalid section directory or unsupported extended numbering");
    std::vector<std::uint32_t> name_offsets;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> extents{
        {0, 64}, {table, table + count * 64}};
    for (unsigned i = 0; i < count; ++i) {
      auto p = table + 64 * i;
      Section s;
      name_offsets.push_back(static_cast<std::uint32_t>(read(p, 4)));
      s.type = read(p + 4, 4);
      s.flags = read(p + 8, 8);
      if (read(p + 16, 8))
        return fail(LinkErrorKind::malformed, p + 16,
                    "ET_REL section has a virtual address");
      s.offset = read(p + 24, 8);
      s.size = read(p + 32, 8);
      s.link = read(p + 40, 4);
      s.info = read(p + 44, 4);
      s.alignment = read(p + 48, 8);
      s.stride = read(p + 56, 8);
      if (i == 0) {
        for (unsigned j = 0; j < 64; ++j)
          if (read(p + j, 1))
            return fail(LinkErrorKind::malformed, p, "Nonempty null section");
      } else {
        if (s.alignment &&
            (!power(s.alignment) || s.alignment > max_host_file_bytes))
          return fail(LinkErrorKind::malformed, p + 48,
                      "Invalid section alignment");
        if (s.size > max_host_file_bytes)
          return fail(LinkErrorKind::resource_limit, p + 32,
                      "Excessive section size");
        if (s.type != 8 && !range(s.offset, s.size))
          return fail(LinkErrorKind::bounds, p + 24, "Section outside object");
        if (s.type != 8 && s.size) {
          if (s.alignment && s.offset % s.alignment)
            return fail(LinkErrorKind::malformed, p + 24,
                        "Misaligned file section");
          extents.emplace_back(s.offset, s.offset + s.size);
        }
        if (s.flags & 2) {
          // Reject writable executable input before page layout. NOBITS is
          // storage, so it cannot supply code or relocation fields.
          if ((s.flags & ~std::uint64_t(0x37)) ||
              (s.type != 1 && s.type != 8) || ((s.flags & 5) == 5) ||
              ((s.flags & 4) && s.type == 8))
            return fail(LinkErrorKind::unsupported, p,
                        "Unsupported allocated section flags/type");
        } else if (s.type != 1 && s.type != 2 && s.type != 3 && s.type != 4 &&
                   s.type != 8)
          return fail(LinkErrorKind::unsupported, p,
                      "Unsupported object section type");
      }
      sections.push_back(s);
    }
    std::sort(extents.begin(), extents.end());
    // Header tables participate in overlap checks too. Otherwise a payload
    // could also masquerade as metadata read by a later parser stage.
    for (std::size_t i = 1; i < extents.size(); ++i)
      if (extents[i].first < extents[i - 1].second)
        return fail(LinkErrorKind::bounds, extents[i].first,
                    "Overlapping file sections/header tables");
    if (sections[names].type != 3 || !sections[names].size ||
        read(sections[names].offset, 1))
      return fail(LinkErrorKind::malformed, table,
                  "Section names require a string table");
    unsigned symtab = 0, abi = 0;
    auto allocated_names = make_name_set(sections.size());
    for (unsigned i = 1; i < count; ++i) {
      if (!string(sections[names], name_offsets[i], sections[i].name))
        return false;
      auto &s = sections[i];
      if ((s.flags & 2) &&
          (s.name.empty() || !allocated_names.insert(s.name).second))
        return fail(LinkErrorKind::malformed, s.offset,
                    "Duplicate/empty allocated section name");
      if (s.name.starts_with(".reemotion.") && s.name != ".reemotion.guest" &&
          s.name != ".reemotion.abi" && s.name != ".reemotion.ee.blocks" &&
          s.name != ".reemotion.vu.blocks" && s.name != ".reemotion.vu0" &&
          s.name != ".reemotion.vu1" && s.name != ".reemotion.iop.modules")
        return fail(LinkErrorKind::unsupported, s.offset,
                    "Reserved package section in input");
      if (s.name == ".note.GNU-stack" && (s.flags & 4))
        return fail(LinkErrorKind::unsupported, s.offset,
                    "Executable host stack requested");
      if (s.type == 2) {
        if (symtab)
          return fail(LinkErrorKind::unsupported, s.offset,
                      "Multiple symbol tables");
        symtab = i;
      }
      if (s.name == ".reemotion.guest")
        guest_section = i;
      if (s.name == ".reemotion.abi")
        abi = i;
      if (s.name == ".reemotion.ee.blocks")
        ee_section = i;
      if (s.name == ".reemotion.vu.blocks")
        vu_section = i;
      if (s.name == ".reemotion.iop.modules")
        iop_section = i;
    }
    if (!symtab || !guest_section || !abi)
      return fail(
          LinkErrorKind::malformed, 0,
          "Missing symbol table, guest initialization or object ABI marker");
    const auto &marker = sections[abi];
    // Cross-check the producer's entry/memory ABI marker with the guest
    // description; a symbol's name alone cannot establish its callable C
    // signature.
    if (marker.type != 1 || marker.flags != 2 || marker.size != 32 ||
        read(marker.offset, 8) != 0x00004a424f4d4552ULL ||
        read(marker.offset + 12, 4) != 3 ||
        read(marker.offset + 24, 4) != REEMOTION_MACHINE_LAYOUT ||
        read(marker.offset + 28, 4))
      return fail(LinkErrorKind::unsupported, marker.offset,
                  "Unsupported object ABI; linker requires 32-byte "
                  "marker/Machine layout5");
    entry_signature = static_cast<std::uint32_t>(read(marker.offset + 8, 4));
    if (entry_signature != 17)
      return fail(LinkErrorKind::unsupported, marker.offset,
                  "Unsupported native entry signature " +
                      std::to_string(entry_signature) +
                      "; linker requires signature17/Machine layout5");
    const auto &blob = sections[guest_section];
    if (blob.type != 1 || blob.flags != 2 ||
        blob.size < runtime::guest_header_bytes || blob.alignment < 8)
      return fail(LinkErrorKind::malformed, blob.offset,
                  "Invalid read-only guest initialization section");
    auto parsed =
        runtime::parse_guest_image(input.subspan(blob.offset, blob.size));
    if (!parsed)
      return fail(LinkErrorKind::malformed, blob.offset + parsed.error().offset,
                  "Guest initialization: " + parsed.error().message);
    guest = std::move(*parsed);
    if (read(marker.offset + 16, 4) != guest.semantic_profile_id ||
        read(marker.offset + 20, 4) != 1)
      return fail(LinkErrorKind::unsupported, marker.offset,
                  "Object and guest numeric registry v1 bindings disagree");
    const auto &syms = sections[symtab];
    // Bound count and stride before following symbol string/section indexes.
    // Extended indexes, weak resolution and cross-object lookup are excluded.
    if (syms.stride != 24 || !syms.size || syms.size / 24 > (1U << 20) ||
        syms.size % 24 || syms.link >= count || sections[syms.link].type != 3 ||
        !syms.info || syms.info > syms.size / 24)
      return fail(LinkErrorKind::malformed, syms.offset,
                  "Invalid symbol table");
    if (!sections[syms.link].size || read(sections[syms.link].offset, 1))
      return fail(LinkErrorKind::malformed, syms.offset,
                  "Invalid symbol string table");
    auto globals = make_name_set(symbols.size());
    for (unsigned i = 0; i < syms.size / 24; ++i) {
      auto p = syms.offset + i * 24;
      Symbol s;
      if (!string(sections[syms.link], read(p, 4), s.name))
        return false;
      s.info = read(p + 4, 1);
      s.other = read(p + 5, 1);
      s.section = read(p + 6, 2);
      s.value = read(p + 8, 8);
      s.size = read(p + 16, 8);
      if (!i) {
        for (unsigned j = 0; j < 24; ++j)
          if (read(p + j, 1))
            return fail(LinkErrorKind::malformed, p, "Invalid null symbol");
      } else {
        auto bind = s.info >> 4, type = s.info & 15;
        if (bind > 1 || type > 4 || (s.other != 0 && s.other != 2) ||
            ((i < syms.info) != (bind == 0)))
          return fail(LinkErrorKind::unsupported, p,
                      "Unsupported symbol binding/type/visibility", s.name);
        if (bind == 1 && (s.name.empty() || !globals.insert(s.name).second))
          return fail(LinkErrorKind::symbol, p,
                      "Duplicate or empty global symbol", s.name);
        if (!s.section) {
          if (bind != 1 || s.value || s.size || (type != 0 && type != 2))
            return fail(LinkErrorKind::symbol, p, "Invalid undefined function",
                        s.name);
          const runtime::ImportContract *contract = nullptr;
          for (auto &c : runtime::runtime_imports)
            if (c.name == s.name)
              contract = &c;
          if (!contract)
            return fail(LinkErrorKind::symbol, p, "Unknown Runtime import",
                        s.name);
          imports.emplace(i, Import{contract, 0, 0, 0});
        } else if (s.section == 0xfff1) {
          if (type != 4 && type != 0)
            return fail(LinkErrorKind::unsupported, p,
                        "Unsupported absolute symbol", s.name);
        } else if (s.section >= count || s.value > sections[s.section].size ||
                   s.size > sections[s.section].size - s.value)
          return fail(LinkErrorKind::bounds, p, "Symbol extent outside section",
                      s.name);
        if (s.name == "reemotion_lowered_m" + std::to_string(guest.id)) {
          if (s.section >= count || !s.section ||
              !(sections[s.section].flags & 4) || type != 2 || bind != 1 ||
              !s.size)
            return fail(LinkErrorKind::symbol, p, "Invalid native entry",
                        s.name);
          entry_symbol = i;
        }
      }
      symbols.push_back(std::move(s));
    }
    if (!entry_symbol)
      return fail(LinkErrorKind::symbol, 0, "Missing native module entry");
    std::set<std::pair<unsigned, std::uint64_t>> patched;
    // Each accepted relocation writes four bytes. Detect overlap across RELA
    // tables so the output cannot depend on the order of overlapping fixups.
    for (unsigned i = 1; i < count; ++i) {
      auto &s = sections[i];
      if (s.type != 4)
        continue;
      if (s.link != symtab || !s.info || s.info >= count || s.stride != 24 ||
          s.size % 24)
        return fail(LinkErrorKind::malformed, s.offset,
                    "Invalid RELA directory");
      if (!(sections[s.info].flags & 2))
        return fail(LinkErrorKind::unsupported, s.offset,
                    "Relocations on non-loadable sections are unsupported");
      if (s.info == abi || s.info == guest_section)
        return fail(
            LinkErrorKind::unsupported, s.offset,
            "Relocations cannot modify object ABI or guest initialization");
      for (unsigned j = 0; j < s.size / 24; ++j) {
        auto p = s.offset + 24 * j, info = read(p + 8, 8), offset = read(p, 8);
        const auto symbol = static_cast<std::uint32_t>(info >> 32),
                   type = static_cast<std::uint32_t>(info);
        if (type != 2 && type != 4 && type != 9 && type != 41 && type != 42)
          return fail(LinkErrorKind::unsupported, p + 8,
                      "Unsupported x86_64 relocation");
        if (!symbol || symbol >= symbols.size())
          return fail(LinkErrorKind::bounds, p + 8,
                      "Relocation symbol outside table");
        auto &target = sections[s.info];
        if (target.type != 1 || offset > target.size ||
            4 > target.size - offset)
          return fail(LinkErrorKind::bounds, p,
                      "Relocation target outside initialized section");
        auto key = std::make_pair(s.info, offset);
        auto next = patched.lower_bound(key);
        if ((next != patched.end() && next->first == s.info &&
             next->second - offset < 4) ||
            (next != patched.begin() && std::prev(next)->first == s.info &&
             offset - std::prev(next)->second < 4))
          return fail(LinkErrorKind::relocation, p,
                      "Overlapping relocation writes");
        patched.insert(key);
        const auto raw = read(p + 16, 8);
        // Reconstruct signed two's-complement addends without converting an
        // out-of-range unsigned integer directly to a signed host value.
        std::int64_t addend = raw <= std::uint64_t(INT64_MAX)
                                  ? static_cast<std::int64_t>(raw)
                                  : -1 - static_cast<std::int64_t>(~raw);
        if (relocations.size() >= max_host_relocations)
          return fail(LinkErrorKind::resource_limit, p,
                      "Excessive relocation count");
        relocations.push_back({s.info, type, symbol, offset, p, addend});
        // Keep GOTPCRELX indirect too: no instruction relaxation or rewriting
        // based on symbol visibility is performed by this linker.
        if (type == 9 || type == 41 || type == 42)
          got.emplace(symbol, 0);
        const auto &sym = symbols[symbol];
        if (sym.section == 0xfff1 ||
            (sym.section && !(sections[sym.section].flags & 2)))
          return fail(LinkErrorKind::unsupported, p,
                      "Relocation requires a loadable symbol", sym.name);
      }
    }
    // Symbols are final before descriptor resolution, so these StringRefs
    // borrow stable names. Repeated catalogue entries usually share one EE
    // wrapper; scanning every local symbol for each entry becomes quadratic
    // on large unoptimized objects.
    llvm::DenseMap<llvm::StringRef, std::uint32_t> symbol_names;
    symbol_names.reserve(symbols.size());
    for (std::uint32_t index = 0; index < symbols.size(); ++index)
      symbol_names.try_emplace(symbols[index].name, index);
    auto symbol_named = [&](llvm::StringRef name) {
      const auto found = symbol_names.find(name);
      return found == symbol_names.end() ? symbols.end()
                                         : symbols.begin() + found->second;
    };
    if (ee_section) {
      const auto &section = sections[ee_section];
      if (section.type != 1 || section.flags != 2)
        return fail(LinkErrorKind::malformed, section.offset,
                    "EE descriptors must be read-only");
      for (uint64_t offset = 0; offset < section.size;) {
        const auto at = section.offset + offset;
        if (section.size - offset < 32)
          return fail(LinkErrorKind::bounds, at, "Truncated EE descriptor");
        const auto length = read(at, 4), count = read(at + 16, 4),
                   names = read(at + 28, 4);
        if (length < 32 || length > section.size - offset || !count ||
            (count & 3) || !names || names > 1024 ||
            length != 32 + names + count || !read(at + 4, 4) ||
            (read(at + 8, 4) & 3) ||
            (read(at + 20, 4) != 1 && read(at + 20, 4) != 0x10001) ||
            (read(at + 20, 4) == 0x10001 && read(at + 8, 4) >= count) ||
            read(at + 8, 4) + count > (1ULL << 32) ||
            read(at + 12, 4) >= guest.mapping.stages.size())
          return fail(LinkErrorKind::malformed, at,
                      "Invalid EE descriptor range or contract");
        const auto *name =
            reinterpret_cast<const char *>(input.data() + at + 32);
        if (name[names - 1] || std::memchr(name, 0, names - 1))
          return fail(LinkErrorKind::malformed, at,
                      "Invalid EE native symbol name");
        auto sym = symbol_named(name);
        if (sym == symbols.end() || !sym->section ||
            sym->section >= sections.size() ||
            !(sections[sym->section].flags & 4) || (sym->info & 15) != 2 ||
            !sym->size)
          return fail(LinkErrorKind::symbol, at, "Missing EE native definition",
                      name);
        auto source = input.subspan(at + 32 + names, count);
        const auto crc = read(at + 24, 4);
        if (runtime::guest_crc32c(source) != crc)
          return fail(LinkErrorKind::malformed, at,
                      "EE source fingerprint mismatch");
        if (ee.size() >= (1U << 20))
          return fail(LinkErrorKind::resource_limit, at,
                      "Excessive EE catalogue");
        ee.push_back({static_cast<uint32_t>(read(at + 4, 4)),
                      static_cast<uint32_t>(read(at + 8, 4)),
                      static_cast<uint32_t>(read(at + 12, 4)),
                      static_cast<uint32_t>(crc),
                      static_cast<uint32_t>(sym - symbols.begin()),
                      static_cast<uint32_t>(count),
                      static_cast<uint32_t>(read(at + 20, 4)),
                      offset + 32 + names});
        offset += length;
      }
      for (const auto &r : relocations)
        if (r.section == ee_section)
          return fail(LinkErrorKind::relocation, r.where,
                      "EE descriptors cannot contain relocations");
    }
    if (vu_section) {
      // Descriptors carry symbol names, not absolute addresses. Resolve them
      // here before emitting package-relative native entry directory records.
      const auto &section = sections[vu_section];
      if (section.type != 1 || section.flags != 2)
        return fail(LinkErrorKind::malformed, section.offset,
                    "VU descriptors must be read-only PROGBITS");
      for (std::uint64_t offset = 0; offset < section.size;) {
        auto at = section.offset + offset;
        if (section.size - offset < 32)
          return fail(LinkErrorKind::bounds, at, "Truncated VU descriptor");
        auto length = read(at, 4), pc = read(at + 4, 4),
             count = read(at + 8, 4), crc = read(at + 12, 4),
             names = read(at + 28, 4);
        const auto signature = read(at + 20, 4);
        const auto unit = signature == REEMOTION_VU1_NATIVE_SIGNATURE ? 1u : 0u;
        const auto capacity =
            unit ? REEMOTION_VU1_MEMORY_BYTES : REEMOTION_VU0_MEMORY_BYTES;
        if (length > section.size - offset || length < 32 || !count ||
            count % 8 || pc > capacity - 8 || (pc & 7) ||
            count > capacity - pc || !names || names > 1024 ||
            length != 32 + names + count)
          return fail(LinkErrorKind::bounds, at,
                      "Invalid VU descriptor extent");
        if (read(at + 16, 4) != 7 ||
            (signature != REEMOTION_VU0_NATIVE_SIGNATURE &&
             signature != REEMOTION_VU1_NATIVE_SIGNATURE) ||
            read(at + 24, 4) != 1)
          return fail(LinkErrorKind::unsupported, at,
                      "VU descriptor requires state7/signature9(VU0) "
                      "or25(VU1)/profile1");
        const auto *first =
            reinterpret_cast<const char *>(input.data() + at + 32);
        if (first[names - 1] || std::memchr(first, 0, names - 1))
          return fail(LinkErrorKind::malformed, at + 32,
                      "Invalid VU symbol name");
        std::string name(first, names - 1);
        auto symbol = symbol_named(name);
        if (symbol == symbols.end() || !symbol->section ||
            symbol->section >= sections.size() ||
            !(sections[symbol->section].flags & 4) ||
            (symbol->info & 15) != 2 || !symbol->size)
          return fail(LinkErrorKind::symbol, at,
                      "VU entry requires a defined code function", name);
        auto source = input.subspan(at + 32 + names, count);
        if (ps2::vu_crc32c(source) != crc)
          return fail(LinkErrorKind::malformed, at,
                      "VU source CRC32C mismatch");
        if (std::any_of(vu.begin(), vu.end(), [&](const auto &b) {
              return b.unit == unit && b.pc == pc &&
                     std::equal(b.source.begin(), b.source.end(),
                                source.begin(), source.end());
            }))
          return fail(LinkErrorKind::malformed, at,
                      "Duplicate VU source candidate");
        if (vu.size() >= 65536)
          return fail(LinkErrorKind::resource_limit, at, "Too many VU blocks");
        vu.push_back({static_cast<std::uint32_t>(pc),
                      static_cast<std::uint32_t>(crc),
                      static_cast<std::uint32_t>(symbol - symbols.begin()),
                      Bytes(source.begin(), source.end()), 0, unit});
        offset += length;
      }
      for (const auto &r : relocations)
        if (r.section == vu_section)
          return fail(LinkErrorKind::unsupported, r.where,
                      "VU descriptors must not contain relocations");
    }
    if (iop_section) {
      const auto &s = sections[iop_section];
      if (s.type != 1 || s.flags != 2)
        return fail(LinkErrorKind::malformed, s.offset,
                    "IOP descriptions require read-only PROGBITS");
      for (std::uint64_t off = 0; off < s.size;) {
        const auto at = s.offset + off;
        if (s.size - off < 16)
          return fail(LinkErrorKind::bounds, at, "Truncated IOP descriptor");
        const auto total = read(at, 4), count = read(at + 4, 4),
                   names = read(at + 8, 4), crc = read(at + 12, 4);
        if (!count || !names || names > 1024 || total != 16 + names + count ||
            total > s.size - off)
          return fail(LinkErrorKind::bounds, at,
                      "Invalid IOP descriptor extent");
        const auto *first =
            reinterpret_cast<const char *>(input.data() + at + 16);
        if (first[names - 1] || std::memchr(first, 0, names - 1))
          return fail(LinkErrorKind::malformed, at, "Invalid IOP native name");
        std::string name(first, names - 1);
        auto image = input.subspan(at + 16 + names, count);
        auto parsed = reemotion::iop::parse_image(image);
        if (!parsed || parsed->source.empty() ||
            runtime::guest_crc32c(image) != crc)
          return fail(LinkErrorKind::malformed, at,
                      "Invalid IOP initialization or CRC32C");
        if (name !=
                "reemotion_iop_m" + std::to_string(parsed->id) + "_native_v1" ||
            std::any_of(iop.begin(), iop.end(),
                        [&](const auto &r) { return r.id == parsed->id; }) ||
            iop.size() >= 64)
          return fail(LinkErrorKind::malformed, at,
                      "Duplicate or incompatible IOP module identity");
        auto sym = symbol_named(name);
        if (sym == symbols.end() || !sym->section ||
            sym->section >= sections.size() ||
            !(sections[sym->section].flags & 4) || (sym->info & 15) != 2 ||
            !sym->size)
          return fail(LinkErrorKind::symbol, at,
                      "IOP native definition is missing", name);
        iop.push_back({parsed->id, parsed->entry,
                       static_cast<unsigned>(sym - symbols.begin()),
                       Bytes(image.begin(), image.end())});
        off += total;
      }
      for (const auto &r : relocations)
        if (r.section == iop_section)
          return fail(LinkErrorKind::unsupported, r.where,
                      "IOP descriptors cannot contain host relocations");
    }
    // An unreferenced undefined name is still a required declared import.
    for (auto &[index, imp] : imports) {
      (void)imp;
      got.emplace(index, 0);
    }
    return true;
  }
  std::uint64_t symbol_address(unsigned index) const {
    // Addresses stay relative to the package base. The loader adds its chosen
    // base only for explicit slot fixups, not for already linked RIP
    // displacements.
    const auto &s = symbols[index];
    return sections[s.section].address + s.value;
  }
  bool displacement(std::uint64_t where, std::uint64_t destination,
                    std::int64_t addend, std::uint64_t diagnostic,
                    const std::string &name) {
    // ELF RELA uses S + A - P, with P at the relocation field. x86's next-RIP
    // bias is part of the addend; widening first prevents arithmetic overflow.
    const __int128 value = static_cast<__int128>(destination) + addend - where;
    if (value < INT32_MIN || value > INT32_MAX)
      return fail(LinkErrorKind::relocation, diagnostic,
                  "Signed 32-bit relocation overflow", name);
    put(where, static_cast<std::uint32_t>(static_cast<std::int32_t>(value)), 4);
    return true;
  }
  bool layout() {
    // Separate readable metadata, executable code and writable binding slots on
    // page boundaries so the loader can seal permissions without mixed RWX
    // pages.
    output.push_back({});
    std::array<std::uint64_t, 3> load_alignment{page, page, page};
    for (const auto &section : sections) {
      if (!(section.flags & 2))
        continue;
      const unsigned bank = section.flags & 4 ? 1 : (section.flags & 1 ? 2 : 0);
      load_alignment[bank] = std::max(load_alignment[bank], section.alignment);
    }
    // Immutable metadata and original read-only sections share the first R
    // segment.
    for (unsigned i = 1; i < sections.size(); ++i)
      if ((sections[i].flags & 7) == 2) {
        sections[i].output = output.size();
        if (!place(sections[i]))
          return false;
        sections[i].address = output.back().address;
      }
    if (!place({".reemotion.ee.directory", 1, 2, 0, ee.size() * 48, 8}))
      return false;
    const auto ee_va = output.back().address;
    if (!place({".reemotion.vu.directory", 1, 2, 0, vu.size() * 40, 8}))
      return false;
    const auto vu_va = output.back().address;
    Bytes vu_source;
    for (auto &record : vu) {
      record.source_offset = vu_source.size();
      vu_source.insert(vu_source.end(), record.source.begin(),
                       record.source.end());
    }
    if (!place({".reemotion.vu.sources", 1, 2, 0, vu_source.size(), 8}))
      return false;
    const auto vu_source_va = output.back().address;
    if (!place({".reemotion.iop.directory", 1, 2, 0, iop.size() * 40, 8}))
      return false;
    const auto iop_va = output.back().address;
    for (auto &record : iop) {
      if (!place({".reemotion.iop.image." + std::to_string(record.id), 1, 2, 0,
                  record.image.size(), 8}))
        return false;
      record.address = output.back().address;
    }
    if (!place({".reemotion.manifest", 1, 2, 0, package_manifest_bytes, 8}))
      return false;
    const auto manifest = output.back().address;
    if (!place({".reemotion.imports", 1, 2, 0,
                imports.size() * package_import_bytes, 8}))
      return false;
    const auto import_va = output.back().address;
    Bytes strings{std::byte{}};
    for (auto &[index, imp] : imports) {
      (void)index;
      imp.name = strings.size();
      for (char c : imp.contract->name)
        strings.push_back(std::byte(c));
      strings.push_back(std::byte{});
    }
    if (!place({".reemotion.names", 1, 2, 0, strings.size(), 1}))
      return false;
    const auto strings_va = output.back().address;
    std::size_t fix_count = got.size() - imports.size();
    // Every import has a GOT slot; remaining slots name package definitions.
    // Only those local pointer values require a loader base adjustment.
    if (!place({".reemotion.fixups", 1, 2, 0, fix_count * 16, 8}))
      return false;
    const auto fixes_va = output.back().address;
    if (!place({".note.reemotion", 7, 2, 0, 56, 4}))
      return false;
    const auto note_va = output.back().address;
    if (!align(page))
      return false;
    const auto read_end = cursor, code_begin = cursor;
    for (unsigned i = 1; i < sections.size(); ++i)
      if ((sections[i].flags & 6) == 6) {
        sections[i].output = output.size();
        if (!place(sections[i]))
          return false;
        sections[i].address = output.back().address;
      }
    if (!place({".reemotion.thunks", 1, 6, 0, imports.size() * 6, 16}))
      return false;
    // jmp [RIP+disp32] preserves the call site's return address. The provider
    // returns directly to its native caller through the same ABI.
    auto thunk = output.back().address;
    for (auto &[index, imp] : imports) {
      (void)index;
      imp.thunk = thunk;
      thunk += 6;
    }
    if (!align(page))
      return false;
    const auto code_end = cursor, write_begin = cursor;
    for (unsigned i = 1; i < sections.size(); ++i)
      if ((sections[i].flags & 3) == 3) {
        sections[i].output = output.size();
        if (!place(sections[i]))
          return false;
        sections[i].address = output.back().address;
      }
    if (!align(page))
      return false;
    if (!place({".reemotion.slots", 1, 3, 0, got.size() * 8, page}))
      return false;
    // Slots occupy their own pages: sealing bindings must not remove write
    // permission from unrelated package data in the RW segment.
    const auto slots_va = output.back().address;
    auto slot = slots_va;
    for (auto &[index, address] : got) {
      address = slot;
      slot += 8;
      if (auto imp = imports.find(index); imp != imports.end())
        imp->second.slot = address;
      else
        fixups.emplace_back(address, symbol_address(index));
    }
    if (!align(page))
      return false;
    // Reserve the slots segment's RW page even for an import-free package.
    if (cursor == write_begin)
      cursor += page;
    const auto write_end = cursor;
    Bytes names{std::byte{}};
    // Non-allocated inspection tables follow the load segments. They describe
    // resolved addresses but are unnecessary for Runtime symbol lookup.
    std::vector<std::uint32_t> sym_names;
    for (const auto &s : symbols) {
      sym_names.push_back(names.size());
      for (char c : s.name)
        names.push_back(std::byte(c));
      names.push_back(std::byte{});
    }
    if (!place({".strtab", 3, 0, 0, names.size(), 1}))
      return false;
    auto str_index = output.size() - 1, str_va = output.back().offset;
    unsigned locals = 0;
    while (locals < symbols.size() && (symbols[locals].info >> 4) == 0)
      ++locals;
    if (!place({".symtab", 2, 0, 0, symbols.size() * 24, 8, 24,
                static_cast<std::uint32_t>(str_index), locals}))
      return false;
    const auto sym_va = output.back().offset;
    Bytes section_names{std::byte{}};
    std::vector<unsigned> section_offsets;
    output.push_back({".shstrtab", 3, 0, 0, 0, 1});
    for (const auto &s : output) {
      section_offsets.push_back(section_names.size());
      for (char c : s.name)
        section_names.push_back(std::byte(c));
      section_names.push_back(std::byte{});
    }
    output.back().offset = cursor;
    output.back().size = section_names.size();
    if (section_names.size() > max_host_file_bytes - cursor)
      return fail(LinkErrorKind::resource_limit, cursor,
                  "Excessive section names");
    cursor += section_names.size();
    if (!align(8))
      return false;
    const auto section_table = cursor;
    if (output.size() >= 0xff00 ||
        output.size() * 64 > max_host_file_bytes - cursor)
      return fail(LinkErrorKind::resource_limit, cursor,
                  "Excessive section directory");
    cursor += output.size() * 64;
    bytes.resize(cursor);
    // Zero initialization supplies padding, NOBITS storage and reserved fields.
    // Copy only initialized sections; layout arithmetic was bounded above.
    for (unsigned i = 1; i < sections.size(); ++i)
      if (sections[i].output && sections[i].type != 8) {
        const auto &s = sections[i];
        std::copy_n(input.begin() + s.offset, s.size,
                    bytes.begin() + s.address);
      }
    std::copy(strings.begin(), strings.end(), bytes.begin() + strings_va);
    std::copy(names.begin(), names.end(), bytes.begin() + str_va);
    std::copy(section_names.begin(), section_names.end(),
              bytes.begin() + output.back().offset);
    // ELF is an inspection envelope. e_entry is a callable native ABI entry,
    // never Linux _start; note/manifest field layouts are specified in
    // host-elf.md.
    put(0, 0x464c457f, 4);
    put(4, 2, 1);
    put(5, 1, 1);
    put(6, 1, 1);
    put(16, 3, 2);
    put(18, 62, 2);
    put(20, 1, 4);
    put(24, symbol_address(entry_symbol), 8);
    put(32, 64, 8);
    put(40, section_table, 8);
    put(52, 64, 2);
    put(54, 56, 2);
    put(56, 5, 2);
    put(58, 64, 2);
    put(60, output.size(), 2);
    put(62, output.size() - 1, 2);
    auto ph = [&](unsigned i, unsigned type, unsigned flags, std::uint64_t off,
                  std::uint64_t size, std::uint64_t alignment) {
      auto p = 64 + i * 56;
      put(p, type, 4);
      put(p + 4, flags, 4);
      put(p + 8, off, 8);
      put(p + 16, off, 8);
      put(p + 24, off, 8);
      put(p + 32, size, 8);
      put(p + 40, size, 8);
      put(p + 48, alignment, 8);
    };
    ph(0, 1, 4, 0, read_end, load_alignment[0]);
    ph(1, 1, 5, code_begin, code_end - code_begin, load_alignment[1]);
    ph(2, 1, 6, write_begin, write_end - write_begin, load_alignment[2]);
    ph(3, 4, 4, note_va, 56, 4);
    ph(4, 0x6474e551, 6, 0, 0, 16);
    put(note_va, 10, 4);
    put(note_va + 4, 32, 4);
    put(note_va + 8, package_note_type, 4);
    constexpr std::string_view note_name = "ReEmotion";
    for (unsigned i = 0; i < note_name.size(); ++i)
      put(note_va + 12 + i, note_name[i], 1);
    auto desc = note_va + 24;
    put(desc, 0x0000474b504d4552ULL, 8);
    put(desc + 8, package_protocol, 4);
    put(desc + 12, 32, 4);
    put(desc + 16, manifest, 8);
    put(desc + 24, package_manifest_bytes, 8);
    put(manifest, 0x004b4e494c4d4552ULL, 8);
    put(manifest + 8, package_protocol, 4);
    put(manifest + 12, package_manifest_bytes, 4);
    put(manifest + 16, 2, 4);
    put(manifest + 20, entry_signature, 4);
    put(manifest + 24, REEMOTION_EE_CONTEXT_LAYOUT, 4);
    put(manifest + 28, REEMOTION_MEMORY_VIEW_LAYOUT, 4);
    put(manifest + 32, guest.id, 4);
    put(manifest + 36, guest.entry_pc, 4);
    put(manifest + 40, symbol_address(entry_symbol), 8);
    put(manifest + 48, symbols[entry_symbol].size, 8);
    put(manifest + 56, sections[guest_section].address, 8);
    put(manifest + 64, sections[guest_section].size, 8);
    put(manifest + 72, import_va, 8);
    put(manifest + 80, imports.size(), 4);
    put(manifest + 84, package_import_bytes, 4);
    put(manifest + 88, slots_va, 8);
    put(manifest + 96, got.size() * 8, 8);
    put(manifest + 104, strings_va, 8);
    put(manifest + 112, strings.size(), 8);
    put(manifest + 120, 1, 4);
    put(manifest + 124, 1, 4);
    put(manifest + 128, fixes_va, 8);
    put(manifest + 136, fixups.size(), 4);
    put(manifest + 140, 16, 4);
    put(manifest + 144, guest.semantic_profile_id, 4);
    put(manifest + 148, guest.timing_profile_id, 4);
    put(manifest + 152, guest.required_features, 8);
    put(manifest + 160, vu_va, 8);
    // VU sources remain raw guest instructions. Native entry RVAs refer to RX
    // code, never to markers or overwritten MicroMem instruction storage.
    put(manifest + 168, vu.size(), 4);
    put(manifest + 172, 40, 4);
    put(manifest + 176, vu_source_va, 8);
    put(manifest + 184, vu_source.size(), 8);
    put(manifest + 192, REEMOTION_VU_STATE_LAYOUT, 4);
    put(manifest + 196, REEMOTION_VU_DIRECTORY_LAYOUT, 4);
    put(manifest + 200, 1, 4);
    put(manifest + 208, iop_va, 8);
    put(manifest + 216, iop.size(), 4);
    put(manifest + 220, 40, 4);
    put(manifest + 224, ee_va, 8);
    put(manifest + 232, ee.size(), 4);
    put(manifest + 236, 48, 4);
    for (unsigned i = 0; i < ee.size(); ++i) {
      const auto &r = ee[i];
      const auto at = ee_va + i * 48;
      put(at, r.image, 4);
      put(at + 4, r.pc, 4);
      put(at + 8, r.stage, 4);
      put(at + 12, r.format, 4);
      put(at + 16, r.crc, 4);
      put(at + 20, r.count, 4);
      put(at + 24, sections[ee_section].address + r.source, 8);
      put(at + 32, symbol_address(r.symbol), 8);
      put(at + 40, symbols[r.symbol].size, 8);
    }
    for (unsigned i = 0; i < iop.size(); ++i) {
      const auto &r = iop[i];
      const auto at = iop_va + i * 40;
      put(at, r.id, 4);
      put(at + 4, r.entry, 4);
      put(at + 8, r.address, 8);
      put(at + 16, r.image.size(), 8);
      put(at + 24, symbol_address(r.symbol), 8);
      put(at + 32, symbols[r.symbol].size, 8);
      std::copy(r.image.begin(), r.image.end(), bytes.begin() + r.address);
    }
    std::copy(vu_source.begin(), vu_source.end(), bytes.begin() + vu_source_va);
    for (unsigned i = 0; i < vu.size(); ++i) {
      auto at = vu_va + i * 40;
      const auto &record = vu[i];
      put(at, record.pc, 4);
      put(at + 4, record.source.size(), 4);
      put(at + 8, record.crc, 4);
      put(at + 12, record.unit, 4);
      put(at + 16, vu_source_va + record.source_offset, 8);
      put(at + 24, symbol_address(record.symbol), 8);
      put(at + 32, symbols[record.symbol].size, 8);
    }

    for (std::size_t i = 0; i < fixups.size(); ++i) {
      put(fixes_va + i * 16, fixups[i].first, 8);
      put(fixes_va + i * 16 + 8, fixups[i].second, 8);
    }
    auto p = import_va;
    for (const auto &[index, imp] : imports) {
      (void)index;
      const auto &c = *imp.contract;
      put(p, imp.name, 4);
      put(p + 4, c.signature, 4);
      put(p + 8, c.abi_version, 4);
      put(p + 12, c.view_layout, 4);
      put(p + 16, c.context_layout, 4);
      put(p + 20, 1, 4);
      put(p + 24, imp.slot, 8);
      put(p + 32, imp.thunk, 8);
      put(p + 40, c.provider_contract, 8);
      put(p + 48, c.input_bytes, 4);
      put(p + 52, c.output_bytes, 4);
      put(imp.thunk, 0x25ff, 2);
      if (!displacement(imp.thunk + 2, imp.slot, -4, imp.thunk,
                        std::string(c.name)))
        return false;
      p += package_import_bytes;
    }
    // GOT references address slots; external calls address thunks; internal
    // calls address definitions. The loader only fills slots, not code
    // relocations.
    for (const auto &r : relocations) {
      const auto where = sections[r.section].address + r.offset;
      std::uint64_t destination;
      if (r.type == 9 || r.type == 41 || r.type == 42)
        destination = got.find(r.symbol)->second;
      else if (auto imp = imports.find(r.symbol); imp != imports.end())
        destination = imp->second.thunk;
      else
        destination = symbol_address(r.symbol);
      if (!displacement(where, destination, r.addend, r.where,
                        symbols[r.symbol].name))
        return false;
    }
    for (unsigned i = 1; i < symbols.size(); ++i) {
      // Keep undefined imports undefined in the inspection symbol table. Their
      // executable resolution lives in declared thunks/slots, not st_value.
      const auto &s = symbols[i];
      auto q = sym_va + i * 24;
      put(q, sym_names[i], 4);
      put(q + 4, s.info, 1);
      put(q + 5, s.other, 1);
      const auto sec =
          s.section < sections.size() ? sections[s.section].output : s.section;
      put(q + 6, sec, 2);
      put(q + 8, sec && sec != 0xfff1 ? symbol_address(i) : s.value, 8);
      put(q + 16, s.size, 8);
    }
    for (unsigned i = 0; i < output.size(); ++i) {
      auto q = section_table + i * 64;
      const auto &s = output[i];
      if (!i)
        continue;
      put(q, section_offsets[i], 4);
      put(q + 4, s.type, 4);
      put(q + 8, s.flags, 8);
      put(q + 16, s.flags & 2 ? s.address : 0, 8);
      put(q + 24, s.offset, 8);
      put(q + 32, s.size, 8);
      put(q + 40, s.link, 4);
      put(q + 44, s.info, 4);
      put(q + 48, s.alignment, 8);
      put(q + 56, s.stride, 8);
    }
    return true;
  }

public:
  explicit Linker(std::span<const std::byte> source) : input(source) {}
  Result<Bytes, LinkError> run() {
    // Failure discards the private partial output. File publication belongs to
    // the driver after this call succeeds.
    if (!parse() || !layout())
      return failure(std::move(error));
    return std::move(bytes);
  }
};
} // namespace
const char *link_error_name(LinkErrorKind kind) noexcept {
  switch (kind) {
  case LinkErrorKind::malformed:
    return "malformed";
  case LinkErrorKind::bounds:
    return "bounds";
  case LinkErrorKind::unsupported:
    return "unsupported";
  case LinkErrorKind::symbol:
    return "symbol";
  case LinkErrorKind::relocation:
    return "relocation";
  case LinkErrorKind::resource_limit:
    return "resource_limit";
  }
  return "unknown";
}
Result<std::vector<std::byte>, LinkError>
link_single_object(std::span<const std::byte> input) {
  return Linker(input).run();
}
} // namespace reemotion::aot
