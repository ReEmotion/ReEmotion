#include "reemotion/ps2/irx.hpp"
#include <algorithm>
#include <cstring>
#include <set>

namespace reemotion::iop {
namespace {
// Allocated IRX sections retain ELF string-merging and MIPS GP-relative
// annotations. These affect object layout, not the installed RAM permissions.
constexpr std::uint32_t allocated_section_flags = 7u | 0x30u | 0x10000000u;
Error invalid(const char *message) {
  return {std::make_error_code(std::errc::executable_format_error), message};
}
bool fits(std::span<const std::byte> bytes, std::uint64_t at,
          std::uint64_t count) {
  return at <= bytes.size() && count <= bytes.size() - at;
}
std::uint32_t get(std::span<const std::byte> bytes, std::size_t at) {
  std::uint32_t value = 0;
  for (unsigned n = 0; n < 4; ++n)
    value |= std::to_integer<std::uint32_t>(bytes[at + n]) << (8 * n);
  return value;
}
void put(std::span<std::byte> bytes, std::size_t at, std::uint32_t value) {
  for (unsigned n = 0; n < 4; ++n)
    bytes[at + n] = std::byte(value >> (8 * n));
}
bool initialized(const IrxImage &image, std::uint32_t at, unsigned count) {
  return std::any_of(
      image.segments.begin(), image.segments.end(), [&](const auto &s) {
        return at >= s.address && at - s.address <= s.bytes.size() &&
               count <= s.bytes.size() - (at - s.address);
      });
}
} // namespace

Result<IrxImage> parse_irx(std::span<const std::byte> bytes) {
  if (bytes.size() > 16 * 1024 * 1024 || !fits(bytes, 0, 52) ||
      std::memcmp(bytes.data(), "\177ELF\1\1\1", 7) ||
      (get(bytes, 16) >> 16) != 8 || get(bytes, 20) != 1 ||
      (get(bytes, 40) & 0xffff) != 52)
    return failure(invalid("Expected a little-endian ELF32 MIPS IRX"));
  const auto type = get(bytes, 16) & 0xffff;
  if (type != 0xff80 && type != 0xff81)
    return failure(
        invalid("Unsupported IRX ELF type (expected 0xff80 or 0xff81)"));
  const auto table = get(bytes, 32), count = get(bytes, 48) & 0xffff;
  if (!count || count > 4096 || (get(bytes, 44) >> 16) != 40 ||
      !fits(bytes, table, std::uint64_t(count) * 40))
    return failure(invalid("Invalid IRX section table"));
  IrxImage result;
  result.source.assign(bytes.begin(), bytes.end());
  result.entry = get(bytes, 24);
  // Some retail IRXs strip the BSS section size while retaining the complete
  // allocation in PT_LOAD.p_memsz. Reserving only section extents lets later
  // modules overwrite this otherwise valid zero-initialized storage.
  const auto programs = get(bytes, 28), program_count = get(bytes, 44) & 0xffff;
  if (program_count) {
    if ((get(bytes, 40) >> 16) != 32 || program_count > 4096 ||
        !fits(bytes, programs, std::uint64_t(program_count) * 32))
      return failure(invalid("Invalid IRX program table"));
    for (unsigned n = 0; n < program_count; ++n) {
      const auto p = programs + n * 32;
      if (get(bytes, p) != 1)
        continue;
      const auto offset = get(bytes, p + 4), address = get(bytes, p + 8),
                 file_size = get(bytes, p + 16), memory = get(bytes, p + 20),
                 alignment = get(bytes, p + 28);
      if (file_size > memory || !fits(bytes, offset, file_size) ||
          address > ram_bytes || memory > ram_bytes - address ||
          (alignment && ((alignment & (alignment - 1)) ||
                         address % alignment != offset % alignment)))
        return failure(invalid("Invalid IRX load extent"));
      result.memory = std::max(result.memory, address + memory);
      result.alignment = std::max(result.alignment, alignment);
    }
  }
  unsigned header_index = 0, module_id = UINT32_MAX;
  for (unsigned n = 1; n < count; ++n) {
    const auto p = table + n * 40, kind = get(bytes, p + 4),
               flags = get(bytes, p + 8), address = get(bytes, p + 12),
               offset = get(bytes, p + 16), size = get(bytes, p + 20),
               alignment = get(bytes, p + 32);
    if ((kind != 8 && !fits(bytes, offset, size)) ||
        (alignment && (alignment & (alignment - 1))))
      return failure(invalid("Invalid IRX section range or alignment"));
    if (kind == 0x70000080) {
      if (header_index || size < 27 ||
          !std::memchr(bytes.data() + offset + 26, 0, size - 26))
        return failure(invalid("Invalid or duplicate IRX module header"));
      header_index = n;
      module_id = get(bytes, offset);
      result.entry = get(bytes, offset + 4);
      result.gp = get(bytes, offset + 8);
      result.version = get(bytes, offset + 24) & 0xffff;
      const auto *name =
          reinterpret_cast<const char *>(bytes.data() + offset + 26);
      result.name = name;
      if (result.name.size() > 255)
        return failure(invalid("IRX module name exceeds 255 bytes"));
      continue;
    }
    if (!(flags & 2) || !size)
      continue;
    if ((kind != 1 && kind != 8) || (flags & ~allocated_section_flags) ||
        address > ram_bytes || size > ram_bytes - address ||
        (alignment && address % alignment))
      return failure(invalid("Unsupported IRX allocated section"));
    result.alignment = std::max(result.alignment, alignment);
    result.memory = std::max(result.memory, address + size);
    IrxSegment segment{address, size, flags, {}};
    if (kind != 8)
      segment.bytes.assign(bytes.begin() + offset,
                           bytes.begin() + offset + size);
    result.segments.push_back(std::move(segment));
  }
  if (!header_index || result.segments.empty() || (result.entry & 3))
    return failure(invalid("IRX module has no valid header, image or entry"));
  std::sort(result.segments.begin(), result.segments.end(),
            [](const auto &a, const auto &b) { return a.address < b.address; });
  std::uint32_t end = 0;
  bool entry = false;
  for (const auto &s : result.segments) {
    if (s.address < end)
      return failure(invalid("Overlapping IRX allocated sections"));
    end = s.address + s.memory;
    entry |= (s.flags & 4) && result.entry >= s.address &&
             result.entry - s.address < s.bytes.size();
  }
  if (!entry)
    return failure(
        invalid("IRX entry is not in initialized executable storage"));
  // irxgen may leave the trailing filename empty. The image-relative
  // IopModuleID then supplies the actual IRX_ID name and version.
  if (result.name.empty() && module_id != UINT32_MAX) {
    for (const auto &s : result.segments) {
      if (module_id < s.address || module_id - s.address > s.bytes.size() ||
          s.bytes.size() - (module_id - s.address) < 8)
        continue;
      const auto offset = module_id - s.address;
      const auto name = get(s.bytes, offset);
      for (const auto &text : result.segments) {
        if (name < text.address || name - text.address >= text.bytes.size())
          continue;
        const auto tail = std::span(text.bytes).subspan(name - text.address);
        const auto end = std::find(tail.begin(), tail.end(), std::byte{});
        if (end == tail.end() || end - tail.begin() > 255)
          return failure(invalid("Invalid IRX module ID name"));
        result.name.assign(reinterpret_cast<const char *>(tail.data()),
                           end - tail.begin());
        result.version = get(s.bytes, offset + 4) & 0xffff;
        break;
      }
      break;
    }
  }
  std::set<std::uint32_t> relocated;
  for (unsigned n = 1; n < count; ++n) {
    const auto p = table + n * 40, kind = get(bytes, p + 4),
               offset = get(bytes, p + 16), size = get(bytes, p + 20);
    if (kind != 9 && kind != 4)
      continue;
    if (kind != 9 || size % 8 || get(bytes, p + 36) != 8)
      return failure(invalid("Unsupported IRX relocation record format"));
    // ps2-irxgen retains the .iopmod entry fixup; that section is not
    // installed.
    if (get(bytes, p + 28) == header_index)
      continue;
    std::vector<unsigned> hi;
    for (unsigned at = 0; at < size; at += 8) {
      const auto address = get(bytes, offset + at),
                 info = get(bytes, offset + at + 4), relocation = info & 255;
      if (!relocation)
        continue;
      if ((address & 3) || !initialized(result, address, 4) ||
          !relocated.insert(address).second)
        return failure(invalid("Invalid IRX relocation location"));
      // IRX fixups are image-relative. irxgen may retain section indices in
      // r_info after stripping the symbol table; they are not ELF symbols.
      if (relocation != 2 && relocation != 4 && relocation != 5 &&
          relocation != 6)
        return failure(invalid("Unsupported IRX relocation type"));
      result.relocations.push_back({address, relocation, 0});
      const auto index = result.relocations.size() - 1;
      if (relocation == 5)
        hi.push_back(index);
      if (relocation == 6) {
        if (hi.empty() && type == 0xff80)
          return failure(invalid("IRX LO16 relocation has no matching HI16"));
        for (const auto index : hi)
          result.relocations[index].pair = address;
        hi.clear();
      }
    }
    if (!hi.empty())
      return failure(invalid("IRX HI16 relocation has no matching LO16"));
  }
  return result;
}

Result<InstalledIrx> install_irx(const IrxImage &image,
                                 std::span<std::byte> ram, std::uint32_t base) {
  if (!image.memory || !image.alignment || base % image.alignment ||
      !fits(ram, base, image.memory) || base > ram_bytes ||
      image.memory > ram_bytes - base)
    return failure(invalid("IRX installation does not fit aligned IOP RAM"));
  std::vector<std::byte> relocated(image.memory);
  std::uint32_t previous = 0;
  bool executable_entry = false;
  for (const auto &s : image.segments) {
    if (!fits(relocated, s.address, s.memory) || s.bytes.size() > s.memory ||
        s.address < previous || (s.flags & ~allocated_section_flags))
      return failure(invalid("Invalid IRX installation segment"));
    previous = s.address + s.memory;
    executable_entry |= (s.flags & 4) && image.entry >= s.address &&
                        image.entry - s.address < s.bytes.size() &&
                        !(image.entry & 3);
    std::copy(s.bytes.begin(), s.bytes.end(), relocated.begin() + s.address);
  }
  const auto original = relocated;
  if (!executable_entry)
    return failure(invalid("IRX installation entry is not executable"));
  for (const auto &r : image.relocations) {
    if (!fits(relocated, r.offset, 4) || (r.offset & 3))
      return failure(invalid("Invalid IRX relocation offset"));
    auto word = get(original, r.offset);
    switch (r.type) {
    case 2:
      word += base;
      break;
    case 4: {
      const auto target = ((word & 0x3ffffff) << 2) + base;
      if (((base + r.offset + 4) ^ target) & 0xf0000000)
        return failure(invalid("IRX jump relocation is out of range"));
      word = (word & 0xfc000000) | ((target >> 2) & 0x3ffffff);
      break;
    }
    case 5: {
      if (!fits(original, r.pair, 4) || (r.pair & 3))
        return failure(invalid("Invalid IRX HI16/LO16 pair"));
      const auto value = (word << 16) +
                         static_cast<std::uint32_t>(
                             static_cast<std::int16_t>(get(original, r.pair))) +
                         base;
      word = (word & 0xffff0000) | (((value + 0x8000) >> 16) & 0xffff);
      break;
    }
    case 6:
      word = (word & 0xffff0000) | ((word + base) & 0xffff);
      break;
    default:
      return failure(invalid("Unsupported IRX relocation at installation"));
    }
    put(relocated, r.offset, word);
  }
  InstalledIrx result{
      base, base + image.entry, base + image.gp, image.memory, {}, {}};
  for (std::uint32_t at = 0; fits(relocated, at, 20); at += 4) {
    if (!initialized(image, at, 20))
      continue;
    const auto magic = get(relocated, at);
    if (magic != 0x41e00000 && magic != 0x41c00000)
      continue;
    if (get(relocated, at + 4))
      return failure(invalid("Invalid IRX library table reserved field"));
    IrxLibrary library;
    library.version = get(relocated, at + 8) & 0xffff;
    library.address = base + at;
    for (unsigned j = 0; j < 8 && relocated[at + 12 + j] != std::byte{}; ++j)
      library.name.push_back(static_cast<char>(relocated[at + 12 + j]));
    if (library.name.empty())
      return failure(invalid("Empty IRX library name"));
    auto cursor = at + 20;
    for (;;) {
      const unsigned width = magic == 0x41e00000 ? 8 : 4;
      if (!initialized(image, cursor, width))
        return failure(invalid("Unterminated IRX library table"));
      const auto word = get(relocated, cursor);
      if (!word && (width == 4 || !get(relocated, cursor + 4)))
        break;
      if (width == 8) {
        const auto ordinal = get(relocated, cursor + 4);
        if (word != 0x03e00008 || (ordinal >> 16) != 0x2400)
          return failure(invalid("Invalid IRX import gate"));
        library.functions.push_back(base + cursor);
        library.ordinals.push_back(ordinal & 0xffff);
      } else {
        if ((word & 3) || word < base || word - base >= image.memory)
          return failure(invalid("IRX export target is outside the module"));
        library.functions.push_back(word);
      }
      cursor += width;
    }
    (magic == 0x41e00000 ? result.imports : result.exports)
        .push_back(std::move(library));
    at = cursor;
  }
  std::copy(relocated.begin(), relocated.end(), ram.begin() + base);
  return result;
}
} // namespace reemotion::iop
