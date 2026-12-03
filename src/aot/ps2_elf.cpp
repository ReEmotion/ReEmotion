#include "reemotion/aot/ps2_elf.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <utility>

namespace reemotion::aot {
namespace {
constexpr std::uint32_t pt_load = 1, pt_dynamic = 2, pt_interp = 3, pt_tls = 7;
constexpr std::uint32_t sht_null = 0, sht_progbits = 1, sht_strtab = 3,
                        sht_nobits = 8;
constexpr std::uint64_t address_space_end = std::uint64_t{1} << 32;

Failure<ElfError> fail(ElfErrorKind kind, std::uint64_t offset,
                       std::string message) {
  return failure(ElfError{kind, offset, std::move(message)});
}

bool power_of_two(std::uint32_t value) {
  return value != 0 && (value & (value - 1)) == 0;
}

struct LoadRange {
  std::uint64_t begin, end;
  std::uint32_t program_index;
};

class Reader {
public:
  explicit Reader(std::span<const std::byte> bytes) : bytes_(bytes) {}

  Result<void, ElfError> range(std::uint64_t offset, std::uint64_t size) const {
    // Subtract only after checking offset; offset+size could wrap on hostile
    // input. Scalar readers rely on this enclosing-record validation.
    if (offset > bytes_.size() || size > bytes_.size() - offset) {
      return fail(ElfErrorKind::bounds, offset,
                  "File range exceeds input bytes");
    }
    return {};
  }

  std::uint8_t u8(std::uint64_t offset) const {
    // Scalar reads follow a validated enclosing record/string extent.
    if (offset >= bytes_.size())
      detail::result_contract_violation("ELF reader: unvalidated scalar read");
    return std::to_integer<std::uint8_t>(
        bytes_[static_cast<std::size_t>(offset)]);
  }

  std::uint16_t u16(std::uint64_t offset) const {
    return static_cast<std::uint16_t>(u8(offset) |
                                      (std::uint16_t{u8(offset + 1)} << 8));
  }

  std::uint32_t u32(std::uint64_t offset) const {
    std::uint32_t result = 0;
    for (unsigned i = 0; i < 4; ++i)
      result |= std::uint32_t{u8(offset + i)} << (8 * i);
    return result;
  }

private:
  std::span<const std::byte> bytes_;
};

Result<void, ElfError> address_range(std::uint32_t address, std::uint32_t size,
                                     std::uint64_t field) {
  // Use an exclusive, widened end: a range may end exactly at 2^32, but
  // wrapped guest addresses must not appear to be a valid small range.
  if (std::uint64_t{address} + size > address_space_end) {
    return fail(ElfErrorKind::bounds, field,
                "Guest address range exceeds the 32-bit address space");
  }
  return {};
}
} // namespace

struct ElfParser {
  static Ps2ElfResult parse(std::vector<std::byte> bytes) {
    // Decode integers explicitly rather than mapping native ELF structs onto
    // possibly unaligned input. Each table is bounded before field reads.
    if (bytes.size() > max_elf_file_bytes) {
      return fail(ElfErrorKind::resource_limit, 0,
                  "ELF exceeds the 256 MiB input limit");
    }
    Reader r(bytes);
    if (auto check = r.range(0, 16); !check)
      return failure(std::move(check).take_error());
    constexpr std::array<std::uint8_t, 4> magic{0x7f, 'E', 'L', 'F'};
    for (std::size_t i = 0; i < magic.size(); ++i) {
      if (r.u8(i) != magic[i])
        return fail(ElfErrorKind::invalid_format, i, "Invalid ELF magic");
    }
    if (r.u8(4) != 1)
      return fail(ElfErrorKind::unsupported, 4, "Only ELF32 is supported");
    if (r.u8(5) != 1)
      return fail(ElfErrorKind::unsupported, 5,
                  "Only little-endian ELF is supported");
    if (r.u8(6) != 1)
      return fail(ElfErrorKind::unsupported, 6,
                  "Unsupported ELF identification version");
    if (auto check = r.range(0, 52); !check)
      return failure(std::move(check).take_error());
    Ps2Elf image;
    auto &h = image.header_;
    h = {r.u8(7),   r.u8(8),   r.u16(16), r.u16(18), r.u32(20),
         r.u32(24), r.u32(28), r.u32(32), r.u32(36), r.u16(40),
         r.u16(42), r.u16(44), r.u16(46), r.u16(48), r.u16(50)};
    if (h.type != 2)
      return fail(ElfErrorKind::unsupported, 16, "Only ET_EXEC is supported");
    if (h.machine != 8)
      return fail(ElfErrorKind::unsupported, 18, "Only EM_MIPS is supported");
    if (h.version != 1)
      return fail(ElfErrorKind::unsupported, 20, "Unsupported ELF version");
    if ((h.flags & 0x00ff0000U) != 0x00920000U) {
      // Match the processor field only; retain unrelated ABI/architecture bits
      // in the result rather than silently normalizing the original flags.
      return fail(ElfErrorKind::unsupported, 36,
                  "The ELF must carry the R5900 machine flag");
    }
    if (h.header_size != 52)
      return fail(ElfErrorKind::invalid_format, 40,
                  "ELF32 header size must be 52");
    if (h.program_count == 0xffff || h.section_name_index == 0xffff ||
        (h.section_offset != 0 && h.section_count == 0) ||
        h.section_count >= 0xff00) {
      return fail(ElfErrorKind::unsupported, 44,
                  "Extended ELF table counts/indices are unsupported");
    }
    if (h.program_count == 0 || h.program_offset < 52 ||
        h.program_entry_size != 32) {
      return fail(ElfErrorKind::invalid_format, 28,
                  "A canonical ELF32 program table is required");
    }
    if (auto check =
            r.range(h.program_offset, std::uint64_t{h.program_count} * 32);
        !check)
      return failure(std::move(check).take_error());
    image.programs_.reserve(h.program_count);
    std::vector<LoadRange> load_ranges;
    bool valid_entry = false;
    for (std::uint32_t i = 0; i < h.program_count; ++i) {
      const auto at = std::uint64_t{h.program_offset} + i * 32;
      ElfProgramHeader p{r.u32(at),      r.u32(at + 4),  r.u32(at + 8),
                         r.u32(at + 12), r.u32(at + 16), r.u32(at + 20),
                         r.u32(at + 24), r.u32(at + 28)};
      if (p.type == pt_dynamic || p.type == pt_interp || p.type == pt_tls) {
        return fail(ElfErrorKind::unsupported, at,
                    "Dynamic linking and TLS are unsupported");
      }
      if (p.file_size != 0 || p.type == pt_load) {
        if (auto check = r.range(p.offset, p.file_size); !check)
          return failure(std::move(check).take_error());
      }
      if (p.type == pt_load) {
        if (p.file_size > p.memory_size) {
          return fail(ElfErrorKind::invalid_format, at + 16,
                      "PT_LOAD file size exceeds memory size");
        }
        if (auto check =
                address_range(p.virtual_address, p.memory_size, at + 8);
            !check)
          return failure(std::move(check).take_error());
        if (p.alignment > 1 &&
            (!power_of_two(p.alignment) ||
             p.offset % p.alignment != p.virtual_address % p.alignment)) {
          return fail(ElfErrorKind::invalid_format, at + 28,
                      "Invalid PT_LOAD alignment or congruence");
        }
        if (p.memory_size != 0)
          load_ranges.push_back(
              {p.virtual_address,
               std::uint64_t{p.virtual_address} + p.memory_size, i});
        // Entry must start in actual instruction bytes, not an executable
        // segment's zero-filled tail. Section classification is checked later.
        if ((p.flags & 1) != 0 && h.entry >= p.virtual_address &&
            std::uint64_t{h.entry} <
                std::uint64_t{p.virtual_address} + p.file_size)
          valid_entry = true;
      }
      image.programs_.push_back(p);
    }
    std::sort(load_ranges.begin(), load_ranges.end(),
              [](const LoadRange &a, const LoadRange &b) {
                return a.begin < b.begin;
              });
    // Include zero-fill tails when checking guest overlap. File payloads alone
    // would miss a BSS allocation colliding with another initialized segment.
    for (std::size_t i = 1; i < load_ranges.size(); ++i) {
      if (load_ranges[i].begin < load_ranges[i - 1].end) {
        return fail(ElfErrorKind::invalid_format, h.program_offset,
                    "Overlapping PT_LOAD guest ranges");
      }
    }
    if (!valid_entry || h.entry % 4 != 0) {
      return fail(
          ElfErrorKind::invalid_format, 24,
          "Entry must be aligned and file-backed in an executable PT_LOAD");
    }

    if (h.section_count == 0) {
      // Stripped executables remain readable, but cannot supply code
      // candidates. In particular an RWE PT_LOAD is not proof that all its
      // bytes are code.
      if (h.section_offset != 0 || h.section_name_index != 0 ||
          (h.section_entry_size != 0 && h.section_entry_size != 40)) {
        return fail(ElfErrorKind::invalid_format, 32,
                    "Inconsistent absent section table");
      }
    } else {
      if (h.section_offset < 52 || h.section_entry_size != 40 ||
          h.section_name_index >= h.section_count) {
        return fail(ElfErrorKind::invalid_format, 32,
                    "Invalid ELF32 section table");
      }
      if (auto check =
              r.range(h.section_offset, std::uint64_t{h.section_count} * 40);
          !check)
        return failure(std::move(check).take_error());
      image.sections_.reserve(h.section_count);
      for (std::uint32_t i = 0; i < h.section_count; ++i) {
        const auto at = std::uint64_t{h.section_offset} + i * 40;
        ElfSectionHeader s{r.u32(at),
                           r.u32(at + 4),
                           r.u32(at + 8),
                           r.u32(at + 12),
                           r.u32(at + 16),
                           r.u32(at + 20),
                           r.u32(at + 24),
                           r.u32(at + 28),
                           r.u32(at + 32),
                           r.u32(at + 36),
                           {}};
        if (i == 0) {
          if (s.type != sht_null || s.name_offset || s.flags || s.address ||
              s.offset || s.size || s.link || s.info || s.alignment ||
              s.entry_size) {
            return fail(ElfErrorKind::invalid_format, at,
                        "Section zero must be the empty SHT_NULL record");
          }
        } else if (s.type != sht_null) {
          // NOBITS describes guest storage only; its offset need not point at
          // readable payload and must not be used to create a file span.
          if (s.type != sht_nobits) {
            if (auto check = r.range(s.offset, s.size); !check)
              return failure(std::move(check).take_error());
          }
          if (s.alignment > 1 && !power_of_two(s.alignment)) {
            return fail(ElfErrorKind::invalid_format, at + 32,
                        "Invalid section alignment");
          }
          if ((s.flags & 2) != 0) {
            if (auto check = address_range(s.address, s.size, at + 12); !check)
              return failure(std::move(check).take_error());
            if (s.alignment > 1 && s.address % s.alignment != 0) {
              return fail(ElfErrorKind::invalid_format, at + 12,
                          "Unaligned allocated section");
            }
          }
        }
        image.sections_.push_back(std::move(s));
      }
      if (h.section_name_index != 0) {
        const auto &strings = image.sections_[h.section_name_index];
        if (strings.type != sht_strtab || strings.size == 0 ||
            r.u8(strings.offset) != 0 ||
            r.u8(std::uint64_t{strings.offset} + strings.size - 1) != 0) {
          return fail(ElfErrorKind::invalid_format, strings.offset,
                      "Invalid section-name string table");
        }
        // Visit names in offset order, scanning shared strings only once.
        std::vector<std::pair<std::uint32_t, std::size_t>> names;
        names.reserve(image.sections_.size());
        for (std::size_t i = 0; i < image.sections_.size(); ++i) {
          const auto offset = image.sections_[i].name_offset;
          if (offset >= strings.size) {
            return fail(ElfErrorKind::bounds, strings.offset,
                        "Section name offset exceeds string table");
          }
          names.emplace_back(offset, i);
        }
        std::sort(names.begin(), names.end());
        std::uint32_t terminator = 0;
        std::size_t total_name_bytes = 0;
        // The checked final NUL bounds every scan. Offsets may point inside a
        // previously scanned name, so reuse its terminator for suffix names.
        for (const auto &[offset, index] : names) {
          if (offset > terminator) {
            terminator = offset;
            while (r.u8(std::uint64_t{strings.offset} + terminator) != 0)
              ++terminator;
          }
          const auto length = terminator - offset;
          // Bound metadata duplication from shared long names.
          if (length > max_elf_file_bytes - total_name_bytes) {
            return fail(ElfErrorKind::resource_limit, strings.offset,
                        "Section names exceed metadata limit");
          }
          total_name_bytes += length;
          const auto *start = reinterpret_cast<const char *>(
              bytes.data() + strings.offset + offset);
          image.sections_[index].name.assign(start, length);
        }
      } else {
        for (const auto &s : image.sections_) {
          if (s.name_offset != 0)
            return fail(ElfErrorKind::invalid_format, h.section_offset,
                        "Section names require a section-name string table");
        }
      }
      for (std::uint32_t i = 1; i < image.sections_.size(); ++i) {
        // Section flags narrow the decoding candidates; exact offset/address
        // correspondence proves that these bytes match the loadable image.
        const auto &s = image.sections_[i];
        if ((s.flags & 6) != 6 || s.size == 0)
          continue;
        if (s.type != sht_progbits)
          return fail(ElfErrorKind::unsupported,
                      std::uint64_t{h.section_offset} + i * 40,
                      "Executable sections must be SHT_PROGBITS");
        bool found = false;
        // Loads are non-overlapping; at most one can contain this address.
        // Seek the last start <= section.address, then require the entire
        // section in its initialized bytes; do not stitch across load ranges.
        auto load =
            std::upper_bound(load_ranges.begin(), load_ranges.end(), s.address,
                             [](std::uint32_t address, const LoadRange &item) {
                               return address < item.begin;
                             });
        if (load != load_ranges.begin()) {
          --load;
          const auto j = load->program_index;
          const auto &p = image.programs_[j];
          const auto delta = std::uint64_t{s.address} - p.virtual_address;
          if ((p.flags & 1) != 0 && delta + s.size <= p.file_size &&
              std::uint64_t{p.offset} + delta == s.offset) {
            image.code_.push_back({i, j, s.address, s.offset, s.size});
            found = true;
          }
        }
        if (!found)
          return fail(
              ElfErrorKind::invalid_format,
              std::uint64_t{h.section_offset} + i * 40,
              "Executable section is not backed by executable PT_LOAD bytes");
      }
    }
    image.bytes_ = std::move(bytes);
    // Parsed metadata owns values; checked payload views borrow this storage.
    // No guest allocation, zero-fill or symbol interpretation happens here.
    return image;
  }
};

const char *elf_error_name(ElfErrorKind kind) noexcept {
  switch (kind) {
  case ElfErrorKind::io:
    return "io";
  case ElfErrorKind::invalid_format:
    return "invalid_format";
  case ElfErrorKind::unsupported:
    return "unsupported";
  case ElfErrorKind::bounds:
    return "bounds";
  case ElfErrorKind::resource_limit:
    return "resource_limit";
  }
  return "unknown";
}

Result<std::span<const std::byte>, ElfError>
Ps2Elf::program_data(std::size_t index) const {
  // Parsing already bounded the payload. This accessor checks only selection;
  // the returned span borrows bytes_ and excludes the segment's zero-fill tail.
  if (index >= programs_.size())
    return fail(ElfErrorKind::bounds, header_.program_offset,
                "Program header index is out of range");
  const auto &p = programs_[index];
  if (p.file_size == 0)
    return std::span<const std::byte>{};
  return file_bytes().subspan(p.offset, p.file_size);
}

Result<std::span<const std::byte>, ElfError>
Ps2Elf::section_data(std::size_t index) const {
  // An empty NOBITS span is not absent guest storage: its memory length remains
  // in section metadata. This accessor exposes initialized file bytes only.
  if (index >= sections_.size())
    return fail(ElfErrorKind::bounds, header_.section_offset,
                "Section header index is out of range");
  const auto &s = sections_[index];
  if (s.type == sht_null || s.type == sht_nobits || s.size == 0)
    return std::span<const std::byte>{};
  return file_bytes().subspan(s.offset, s.size);
}

Ps2ElfResult parse_ps2_elf(std::vector<std::byte> bytes) {
  return ElfParser::parse(std::move(bytes));
}

Ps2ElfResult read_ps2_elf(const std::filesystem::path &path) {
  std::ifstream stream(path, std::ios::binary | std::ios::ate);
  if (!stream)
    return fail(ElfErrorKind::io, 0, "Unable to open ELF file");
  const auto size = stream.tellg();
  // Check the cap before allocating; no-exception allocation failure is fatal
  // and is not an alternative recoverable resource-limit path.
  if (size < 0)
    return fail(ElfErrorKind::io, 0, "Unable to determine ELF file size");
  if (static_cast<std::uint64_t>(size) > max_elf_file_bytes) {
    return fail(ElfErrorKind::resource_limit, 0,
                "ELF exceeds the 256 MiB input limit");
  }
  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  stream.seekg(0);
  if (!bytes.empty())
    stream.read(reinterpret_cast<char *>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
  if (!stream)
    return fail(ElfErrorKind::io, 0, "Unable to read complete ELF file");
  return parse_ps2_elf(std::move(bytes));
}
} // namespace reemotion::aot
