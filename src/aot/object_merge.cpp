#include "reemotion/aot/host_linker.hpp"
#include <algorithm>
#include <llvm/ADT/StringMap.h>
#include <llvm/ADT/StringSet.h>
#include <map>

namespace reemotion::aot {
namespace {
using Bytes = std::vector<std::byte>;
struct Section {
  std::string name;
  uint32_t type{}, link{}, info{};
  uint64_t flags{}, offset{}, size{}, align{}, stride{};
  Bytes data;
};
struct Symbol {
  std::string name;
  uint8_t info{}, other{};
  uint16_t section{};
  uint64_t value{}, size{};
};
struct Rela {
  uint32_t section{}, symbol{}, type{};
  uint64_t offset{}, addend{};
};
uint64_t read(std::span<const std::byte> b, uint64_t p, unsigned n) {
  uint64_t v = 0;
  for (unsigned k = 0; k < n; ++k)
    v |= uint64_t(std::to_integer<uint8_t>(b[p + k])) << (8 * k);
  return v;
}
void put(Bytes &b, uint64_t p, uint64_t v, unsigned n) {
  for (unsigned k = 0; k < n; ++k)
    b[p + k] = std::byte(v >> (8 * k));
}
uint32_t name(Bytes &b, const std::string &s) {
  auto p = b.size();
  for (char c : s)
    b.push_back(std::byte(c));
  b.push_back(std::byte{});
  return p;
}
Result<Bytes, LinkError>
merge(std::span<const std::span<const std::byte>> inputs) {
  auto fail = [](LinkErrorKind k, uint64_t p, std::string s,
                 std::string symbol = {}) -> Result<Bytes, LinkError> {
    return failure(LinkError{k, p, std::move(symbol), std::move(s)});
  };
  if (inputs.empty())
    return fail(LinkErrorKind::malformed, 0, "No input objects");
  std::vector<Section> sections(1);
  std::vector<Symbol> symbols(1);
  std::vector<Rela> relocations;
  llvm::StringMap<unsigned> section_index, globals;
  size_t total = 0, copied_names = 0;
  unsigned architecture = 0;
  for (auto input : inputs) {
    if (input.size() > max_host_file_bytes - total)
      return fail(LinkErrorKind::resource_limit, 0,
                  "Combined objects exceed 256 MiB");
    total += input.size();
    auto range = [&](uint64_t p, uint64_t n) {
      return p <= input.size() && n <= input.size() - p;
    };
    if (!range(0, 64))
      return fail(LinkErrorKind::bounds, 0, "Truncated object header");
    if (read(input, 0, 4) != 0x464c457f || read(input, 4, 1) != 2 ||
        read(input, 5, 1) != 1 || read(input, 6, 1) != 1 ||
        read(input, 16, 2) != 1 ||
        (read(input, 18, 2) != 62 && read(input, 18, 2) != 183) ||
        read(input, 20, 4) != 1)
      return fail(
          LinkErrorKind::unsupported, 0,
          "Requires little-endian x86_64/AArch64 ELF64 ET_REL version1");
    if (architecture && architecture != read(input, 18, 2))
      return fail(LinkErrorKind::unsupported, 18, "Mixed object architectures");
    architecture = read(input, 18, 2);
    if (read(input, 7, 1) || read(input, 8, 8) || read(input, 24, 8) ||
        read(input, 32, 8) || read(input, 48, 4) || read(input, 52, 2) != 64 ||
        read(input, 54, 4) || read(input, 58, 2) != 64)
      return fail(LinkErrorKind::unsupported, 0,
                  "Unsupported object header fields");
    const auto table = read(input, 40, 8), count = read(input, 60, 2),
               strings = read(input, 62, 2);
    if (!count || count >= 0xff00 || !strings || strings >= count ||
        table < 64 || table % 8 || !range(table, count * 64))
      return fail(LinkErrorKind::bounds, 40, "Invalid object section table");
    std::vector<Section> source(count);
    std::vector<std::pair<uint64_t, uint64_t>> extents{
        {0, 64}, {table, table + count * 64}};
    unsigned symtab = 0;
    for (unsigned j = 0; j < count; ++j) {
      auto p = table + j * 64;
      auto &s = source[j];
      s.type = read(input, p + 4, 4);
      s.flags = read(input, p + 8, 8);
      s.offset = read(input, p + 24, 8);
      s.size = read(input, p + 32, 8);
      s.link = read(input, p + 40, 4);
      s.info = read(input, p + 44, 4);
      s.align = read(input, p + 48, 8);
      s.stride = read(input, p + 56, 8);
      if (!j) {
        for (unsigned k = 0; k < 64; ++k)
          if (read(input, p + k, 1))
            return fail(LinkErrorKind::malformed, p, "Nonempty null section");
        continue;
      }
      if (read(input, p + 16, 8) ||
          (s.align &&
           ((s.align & (s.align - 1)) || s.align > max_host_file_bytes)) ||
          s.size > max_host_file_bytes)
        return fail(LinkErrorKind::malformed, p,
                    "Invalid object section layout");
      if (s.type != 8 && (!range(s.offset, s.size) ||
                          (s.size && s.align && s.offset % s.align)))
        return fail(LinkErrorKind::bounds, p, "Invalid object section extent");
      if (s.type != 8 && s.size)
        extents.emplace_back(s.offset, s.offset + s.size);
      if ((s.flags & 2)
              ? ((s.flags & ~uint64_t(0x37)) || (s.type != 1 && s.type != 8) ||
                 ((s.flags & 5) == 5) || ((s.flags & 4) && s.type == 8))
              : (s.type != 1 && s.type != 2 && s.type != 3 && s.type != 4 &&
                 s.type != 8))
        return fail(LinkErrorKind::unsupported, p,
                    "Unsupported input section type/flags");
      if (s.type == 2) {
        if (symtab)
          return fail(LinkErrorKind::unsupported, p, "Multiple symbol tables");
        symtab = j;
      }
      if (s.type == 3 && (!s.size || input[s.offset] != std::byte{} ||
                          input[s.offset + s.size - 1] != std::byte{}))
        return fail(LinkErrorKind::malformed, s.offset,
                    "String table must start and end with NUL");
    }
    std::sort(extents.begin(), extents.end());
    for (size_t j = 1; j < extents.size(); ++j)
      if (extents[j].first < extents[j - 1].second)
        return fail(LinkErrorKind::bounds, extents[j].first,
                    "Overlapping object sections");
    auto string = [&](unsigned section, uint64_t off, std::string &out) {
      if (section >= count || source[section].type != 3 ||
          off >= source[section].size)
        return false;
      const auto &s = source[section];
      uint64_t end = off;
      while (end < s.size && end - off < max_host_file_bytes - copied_names &&
             input[s.offset + end] != std::byte{})
        ++end;
      if (end == s.size || end - off >= max_host_file_bytes - copied_names)
        return false;
      copied_names += end - off + 1;
      out.assign(reinterpret_cast<const char *>(input.data() + s.offset + off),
                 end - off);
      return true;
    };
    llvm::StringSet<> allocated_names;
    static_cast<llvm::StringMap<std::nullopt_t> &>(allocated_names) =
        llvm::StringMap<std::nullopt_t>(count);
    llvm::StringSet<> symbol_names;
    std::vector<unsigned> indices(count);
    std::vector<uint64_t> bases(count);
    for (unsigned j = 1; j < count; ++j) {
      auto &s = source[j];
      if (!string(strings, read(input, table + j * 64, 4), s.name))
        return fail(LinkErrorKind::malformed, table + j * 64,
                    "Invalid section name");
      if (s.name == ".note.GNU-stack" && (s.flags & 4))
        return fail(LinkErrorKind::unsupported, s.offset,
                    "Executable host stack requested");
      if (!(s.flags & 2))
        continue;
      if (s.name.empty() || !allocated_names.insert(s.name).second)
        return fail(LinkErrorKind::malformed, s.offset,
                    "Empty allocated section name");
      auto [it, inserted] = section_index.try_emplace(s.name, sections.size());
      if (inserted) {
        sections.push_back(s);
        sections.back().size = 0;
        sections.back().data.clear();
      } else if (s.name == ".reemotion.guest" || s.name == ".reemotion.abi")
        return fail(LinkErrorKind::malformed, s.offset,
                    "Duplicate package metadata owner");
      unsigned index = it->second;
      auto &dest = sections[index];
      if (dest.type != s.type || dest.flags != s.flags ||
          dest.stride != s.stride)
        return fail(LinkErrorKind::unsupported, s.offset,
                    "Incompatible same-name sections");
      uint64_t align = std::max<uint64_t>(s.align, 1),
               base = (dest.size + align - 1) & ~(align - 1);
      if (base > max_host_file_bytes || s.size > max_host_file_bytes - base)
        return fail(LinkErrorKind::resource_limit, s.offset,
                    "Combined section exceeds limit");
      indices[j] = index;
      bases[j] = base;
      dest.align = std::max(dest.align, s.align);
      dest.size = base + s.size;
      if (s.type != 8) {
        dest.data.resize(dest.size);
        std::copy_n(input.begin() + s.offset, s.size, dest.data.begin() + base);
      }
    }
    if (!symtab)
      return fail(LinkErrorKind::malformed, 0, "Missing symbol table");
    const auto &st = source[symtab];
    if (st.stride != 24 || !st.size || st.size % 24 ||
        st.size / 24 > (1U << 20) || !st.info || st.info > st.size / 24 ||
        st.link >= count || source[st.link].type != 3)
      return fail(LinkErrorKind::malformed, st.offset, "Invalid symbol table");
    if (st.size / 24 > (1U << 20) - symbols.size())
      return fail(LinkErrorKind::resource_limit, st.offset,
                  "Combined symbol count exceeds limit");
    std::vector<unsigned> remap(st.size / 24);
    for (unsigned j = 0; j < remap.size(); ++j) {
      uint64_t p = st.offset + j * 24;
      Symbol s;
      if (!j) {
        for (unsigned k = 0; k < 24; ++k)
          if (read(input, p + k, 1))
            return fail(LinkErrorKind::malformed, p, "Nonempty null symbol");
        continue;
      }
      if (!string(st.link, read(input, p, 4), s.name))
        return fail(LinkErrorKind::malformed, p, "Invalid symbol name");
      s.info = read(input, p + 4, 1);
      s.other = read(input, p + 5, 1);
      s.section = read(input, p + 6, 2);
      s.value = read(input, p + 8, 8);
      s.size = read(input, p + 16, 8);
      unsigned bind = s.info >> 4, type = s.info & 15;
      if (bind > 1 || type > 4 || (s.other != 0 && s.other != 2) ||
          ((j < st.info) != (bind == 0)))
        return fail(LinkErrorKind::unsupported, p, "Unsupported symbol",
                    s.name);
      if (s.section && s.section != 0xfff1) {
        if (s.section >= count || s.value > source[s.section].size ||
            s.size > source[s.section].size - s.value)
          return fail(LinkErrorKind::bounds, p, "Symbol outside section",
                      s.name);
        if (!indices[s.section]) {
          if (bind)
            return fail(LinkErrorKind::unsupported, p,
                        "Global in non-loadable section", s.name);
          continue;
        }
        s.value += bases[s.section];
        s.section = indices[s.section];
      } else if (!s.section &&
                 (bind != 1 || s.value || s.size || (type != 0 && type != 2)))
        return fail(LinkErrorKind::symbol, p, "Invalid undefined symbol",
                    s.name);
      if (bind) {
        if (s.name.empty() || !symbol_names.insert(s.name).second)
          return fail(LinkErrorKind::symbol, p, "Empty global symbol");
        auto [it, inserted] = globals.try_emplace(s.name, symbols.size());
        remap[j] = it->second;
        if (inserted)
          symbols.push_back(s);
        else {
          auto &old = symbols[it->second];
          if (old.section && s.section)
            return fail(LinkErrorKind::symbol, p, "Duplicate global definition",
                        s.name);
          if (s.section)
            old = s;
        }
      } else {
        remap[j] = symbols.size();
        symbols.push_back(s);
      }
    }
    for (unsigned j = 1; j < count; ++j)
      if (source[j].type == 4) {
        const auto &r = source[j];
        if (r.link != symtab || !r.info || r.info >= count ||
            !indices[r.info] || r.stride != 24 || r.size % 24)
          return fail(LinkErrorKind::malformed, r.offset,
                      "Invalid relocation table");
        for (uint64_t p = r.offset; p < r.offset + r.size; p += 24) {
          auto info = read(input, p + 8, 8);
          unsigned sym = info >> 32;
          auto off = read(input, p, 8);
          if (!sym || sym >= remap.size() || !remap[sym] ||
              off > source[r.info].size || 4 > source[r.info].size - off)
            return fail(LinkErrorKind::bounds, p,
                        "Invalid relocation target/symbol");
          if (relocations.size() >= max_host_relocations)
            return fail(LinkErrorKind::resource_limit, p,
                        "Combined relocation count exceeds limit");
          relocations.push_back({indices[r.info], remap[sym], uint32_t(info),
                                 bases[r.info] + off, read(input, p + 16, 8)});
        }
      }
  }
  // ELF places locals before globals. Relocations are renumbered after the
  // final prevailing definition is known; local names stay object-scoped.
  std::vector<unsigned> order{0}, remap(symbols.size());
  for (unsigned i = 1; i < symbols.size(); ++i)
    if (!(symbols[i].info >> 4))
      order.push_back(i);
  unsigned first_global = order.size();
  for (unsigned i = 1; i < symbols.size(); ++i)
    if (symbols[i].info >> 4)
      order.push_back(i);
  Bytes str{std::byte{}}, sym(order.size() * 24);
  for (unsigned n = 0; n < order.size(); ++n) {
    auto i = order[n];
    remap[i] = n;
    if (!n)
      continue;
    auto &s = symbols[i];
    put(sym, n * 24, name(str, s.name), 4);
    put(sym, n * 24 + 4, s.info, 1);
    put(sym, n * 24 + 5, s.other, 1);
    put(sym, n * 24 + 6, s.section, 2);
    put(sym, n * 24 + 8, s.value, 8);
    put(sym, n * 24 + 16, s.size, 8);
  }
  const unsigned strtab = sections.size();
  sections.push_back(
      {".strtab", 3, 0, 0, 0, 0, str.size(), 1, 0, std::move(str)});
  const unsigned symtab = sections.size();
  sections.push_back({".symtab", 2, strtab, first_global, 0, 0, sym.size(), 8,
                      24, std::move(sym)});
  std::map<unsigned, Bytes> relas;
  for (auto &r : relocations) {
    auto &b = relas[r.section];
    auto p = b.size();
    b.resize(p + 24);
    put(b, p, r.offset, 8);
    put(b, p + 8, (uint64_t(remap[r.symbol]) << 32) | r.type, 8);
    put(b, p + 16, r.addend, 8);
  }
  for (auto &[target, b] : relas)
    sections.push_back({".rela" + sections[target].name, 4, symtab, target, 0,
                        0, b.size(), 8, 24, std::move(b)});
  unsigned shstr = sections.size();
  sections.push_back({".shstrtab", 3, 0, 0, 0, 0, 0, 1, 0, {}});
  Bytes names{std::byte{}};
  std::vector<unsigned> offsets{0};
  for (unsigned i = 1; i < sections.size(); ++i)
    offsets.push_back(name(names, sections[i].name));
  sections[shstr].data = std::move(names);
  sections[shstr].size = sections[shstr].data.size();
  if (sections.size() >= 0xff00)
    return fail(LinkErrorKind::resource_limit, 0, "Too many merged sections");
  Bytes out(64);
  for (unsigned i = 1; i < sections.size(); ++i) {
    auto &s = sections[i];
    auto a = std::max<uint64_t>(s.align, 1);
    auto p = (out.size() + a - 1) & ~(a - 1);
    if (p > max_host_file_bytes || s.size > max_host_file_bytes - p)
      return fail(LinkErrorKind::resource_limit, 0,
                  "Merged object exceeds limit");
    out.resize(p);
    s.offset = p;
    if (s.type != 8)
      out.insert(out.end(), s.data.begin(), s.data.end());
  }
  out.resize((out.size() + 7) & ~size_t(7));
  uint64_t table = out.size();
  if (sections.size() * 64 > max_host_file_bytes - table)
    return fail(LinkErrorKind::resource_limit, 0, "Merged table exceeds limit");
  out.resize(table + sections.size() * 64);
  put(out, 0, 0x464c457f, 4);
  put(out, 4, 2, 1);
  put(out, 5, 1, 1);
  put(out, 6, 1, 1);
  put(out, 16, 1, 2);
  put(out, 18, architecture, 2);
  put(out, 20, 1, 4);
  put(out, 40, table, 8);
  put(out, 52, 64, 2);
  put(out, 58, 64, 2);
  put(out, 60, sections.size(), 2);
  put(out, 62, shstr, 2);
  for (unsigned i = 1; i < sections.size(); ++i) {
    auto p = table + i * 64;
    auto &s = sections[i];
    put(out, p, offsets[i], 4);
    put(out, p + 4, s.type, 4);
    put(out, p + 8, s.flags, 8);
    put(out, p + 24, s.offset, 8);
    put(out, p + 32, s.size, 8);
    put(out, p + 40, s.link, 4);
    put(out, p + 44, s.info, 4);
    put(out, p + 48, s.align, 8);
    put(out, p + 56, s.stride, 8);
  }
  return out;
}
} // namespace
Result<std::vector<std::byte>, LinkError>
merge_relocatable_objects(std::span<const std::span<const std::byte>> inputs) {
  return merge(inputs);
}
Result<std::vector<std::byte>, LinkError>
link_objects(std::span<const std::span<const std::byte>> inputs) {
  if (inputs.size() == 1)
    return link_single_object(inputs.front());
  auto object = merge(inputs);
  if (!object)
    return failure(object.error());
  return link_single_object(*object);
}
} // namespace reemotion::aot
