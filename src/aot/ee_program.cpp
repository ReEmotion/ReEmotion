#include "ee_program_input.hpp"
#include "reemotion/ir/static_tlb.hpp"
#include "reemotion/support/ee_code_capture.hpp"
#include "reemotion/support/file_io.hpp"
#include "stub/static_mapping.h"
#include <algorithm>
#include <set>

namespace reemotion::aot {
namespace {
ir::IrError error(std::uint64_t at, std::string message) {
  return {ir::IrErrorKind::malformed, at, std::move(message)};
}
std::uint32_t get(std::span<const std::byte> b, std::size_t p, unsigned n = 4) {
  std::uint32_t value = 0;
  for (unsigned i = 0; i < n; ++i)
    value |= std::to_integer<std::uint32_t>(b[p + i]) << (8 * i);
  return value;
}
void put(std::vector<std::byte> &b, std::size_t p, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    b[p + i] = std::byte((value >> (8 * i)) & 255);
}
// Some overlay-aware link scripts reserve the same zero-file-size window for
// several alternatives. Normalize only identical-base reservations with the
// same physical address, flags and alignment. Initialized overlaps and every
// other malformed ELF still go through the strict product reader unchanged.
void coalesce_reservations(std::vector<std::byte> &b) {
  if (b.size() < 52 || get(b, 0) != 0x464c457f || get(b, 4, 2) != 0x101 ||
      get(b, 16, 2) != 2 || get(b, 18, 2) != 8 || get(b, 42, 2) != 32)
    return;
  const auto offset = get(b, 28), count = get(b, 44, 2);
  if (offset > b.size() || std::uint64_t(count) * 32 > b.size() - offset)
    return;
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto p = offset + i * 32;
    if (get(b, p) != 1 || get(b, p + 16) || !get(b, p + 20) ||
        std::uint64_t(get(b, p + 8)) + get(b, p + 20) > (1ULL << 32))
      continue;
    for (std::uint32_t j = i + 1; j < count; ++j) {
      const auto q = offset + j * 32;
      const auto alignment = get(b, q + 28);
      if (get(b, q) != 1 || get(b, q + 16) || !get(b, q + 20) ||
          get(b, p + 8) != get(b, q + 8) || get(b, p + 12) != get(b, q + 12) ||
          get(b, p + 24) != get(b, q + 24) ||
          get(b, p + 28) != get(b, q + 28) || get(b, q + 4) > b.size() ||
          (alignment > 1 &&
           ((alignment & (alignment - 1)) ||
            get(b, q + 4) % alignment != get(b, q + 8) % alignment)) ||
          std::uint64_t(get(b, q + 8)) + get(b, q + 20) > (1ULL << 32))
        continue;
      put(b, p + 20, std::max(get(b, p + 20), get(b, q + 20)));
      std::fill_n(b.begin() + q, 32, std::byte{0});
    }
  }
}
bool contains(const ir::SourceImage &image, std::uint32_t pc) {
  if (pc & 3)
    return false;
  for (const auto &r : image.regions)
    if (pc >= r.guest_start &&
        std::uint64_t(pc - r.guest_start) + 4 <= r.byte_count)
      return true;
  return false;
}
Result<EeImage, ir::IrError>
adapt(detail::EeInputFile input, std::uint32_t id, std::uint32_t budget,
      std::vector<EeDiscoveryBoundary> &boundaries) {
  ir::SourceImage image;
  image.id = id;
  std::vector<std::uint32_t> roots;
  if (input.bytes.size() >= 4 && get(input.bytes, 0) == 0x464c457f) {
    if (input.base)
      return failure(
          error(0, "An ELF image already defines its load addresses"));
    const auto original = input.bytes;
    if (support::memory_hash_backend() != support::MemoryHashBackend::gxhash128)
      return failure(error(0, "ELF identity requires host AES support"));
    image.elf_hash = support::memory_hash(original);
    coalesce_reservations(input.bytes);
    auto elf = parse_ps2_elf(std::move(input.bytes));
    if (!elf)
      return failure(error(elf.error().offset, elf.error().message));
    for (std::size_t i = 0; i < elf->programs().size(); ++i) {
      const auto &p = elf->programs()[i];
      if (p.type != 1 || !p.memory_size)
        continue;
      // Normalization changes only parsing metadata. Guest initialization
      // always retains the original file bytes, even if an ELF loads its own
      // program-header table as data.
      const auto bytes = std::span(original).subspan(p.offset, p.file_size);
      image.regions.push_back({p.virtual_address, p.file_size,
                               image.bytes.size(), p.memory_size, p.flags,
                               std::max(p.alignment, 1U), p.physical_address});
      image.bytes.insert(image.bytes.end(), bytes.begin(), bytes.end());
    }
    roots.push_back(elf->header().entry);
    std::set<std::uint32_t> symbols;
    for (std::size_t i = 0; i < elf->sections().size(); ++i) {
      const auto &s = elf->sections()[i];
      if (s.type != 2)
        continue;
      if (s.entry_size != 16 || s.size % 16 ||
          s.link >= elf->sections().size() || elf->sections()[s.link].type != 3)
        return failure(error(s.offset, "Malformed ELF function symbol table"));
      auto bytes = elf->section_data(i);
      if (!bytes)
        return failure(error(bytes.error().offset, bytes.error().message));
      for (std::size_t p = 0; p < bytes->size(); p += 16) {
        const auto section = get(*bytes, p + 14, 2), pc = get(*bytes, p + 4);
        const auto info = get(*bytes, p + 12, 1);
        const auto type = info & 15, binding = info >> 4;
        // Legacy assembly (including SDK libmpeg) often exports entry labels
        // without STT_FUNC. A defined global/weak label in executable bytes is
        // explicit code evidence too; do not scan data or promote local labels.
        const bool entry =
            type == 2 ||
            (type == 0 && (binding == 1 || binding == 2) && !(pc & 3));
        if (entry && section && section < elf->sections().size() &&
            (elf->sections()[section].flags & 4) && contains(image, pc))
          symbols.insert(pc);
        if (symbols.size() > 65536)
          return failure(
              error(s.offset + p, "EE executable-root limit exceeded"));
      }
    }
    roots.insert(roots.end(), symbols.begin(), symbols.end());
  } else if (input.bytes.size() >= 4 && get(input.bytes, 0) == 0x336f574d) {
    if (input.bytes.size() < 256 ||
        get(input.bytes, 16) != input.bytes.size() - 256)
      return failure(error(16, "Invalid MWo3 payload length"));
    const auto base = get(input.bytes, 8), bss = get(input.bytes, 20);
    const auto begin = get(input.bytes, 24), end = get(input.bytes, 28);
    const auto memory = std::uint64_t(input.bytes.size()) + bss;
    if ((input.base && *input.base != base) || (base & 3) ||
        memory > UINT32_MAX || std::uint64_t(base) + memory > (1ULL << 32) ||
        (begin & 3) || (end & 3) || begin > end || begin < base ||
        std::uint64_t(end) > std::uint64_t(base) + input.bytes.size())
      return failure(
          error(8, "Invalid MWo3 load address, BSS or constructor table"));
    image.bytes = std::move(input.bytes);
    image.regions.push_back(
        {base, static_cast<std::uint32_t>(image.bytes.size()), 0,
         static_cast<std::uint32_t>(memory), 6, 4, base & 0x1fffffffU});
    for (std::uint64_t p = begin - base; p < end - base; p += 4) {
      if (roots.size() >= 65536 || boundaries.size() >= 65536)
        return failure(error(p, "MWo3 discovery record limit exceeded"));
      const auto pc = get(image.bytes, p);
      if (!pc || pc == UINT32_MAX)
        continue;
      if (contains(image, pc))
        roots.push_back(pc);
      else
        boundaries.push_back({id, base,
                              "MWo3 constructor targets another image; no "
                              "local code root inferred"});
    }
    if (roots.empty() && input.entries.empty())
      boundaries.push_back({id, base,
                            "MWo3 load metadata found without executable-root "
                            "evidence; preserved as data"});
  } else {
    if (!input.base || input.bytes.empty() || input.bytes.size() > UINT32_MAX ||
        (*input.base & 3) ||
        std::uint64_t(*input.base) + input.bytes.size() > (1ULL << 32))
      return failure(error(0, "Raw overlay input requires an aligned load "
                              "address and bounded bytes"));
    const auto base = *input.base;
    image.bytes = std::move(input.bytes);
    image.regions.push_back({base,
                             static_cast<std::uint32_t>(image.bytes.size()), 0,
                             static_cast<std::uint32_t>(image.bytes.size()), 6,
                             4, base & 0x1fffffffU});
  }
  for (auto pc : input.entries) {
    if (!contains(image, pc))
      return failure(
          error(pc, "Explicit EE image root is outside initialized bytes"));
    roots.push_back(pc);
  }
  if (!roots.empty()) {
    const auto entry = roots.front();
    std::sort(roots.begin(), roots.end());
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    roots.erase(std::find(roots.begin(), roots.end(), entry));
    roots.insert(roots.begin(), entry);
    for (auto &r : image.regions)
      if (std::any_of(roots.begin(), roots.end(), [&](auto pc) {
            return pc >= r.guest_start &&
                   std::uint64_t(pc - r.guest_start) + 4 <= r.byte_count;
          }))
        r.flags |= 1;
  }
  return discover_ee_image(std::move(image), roots, {id, 1, 1, id},
                           std::move(input.name), boundaries, budget);
}
} // namespace
Result<EeProgram, ir::IrError>
read_ee_program(const std::filesystem::path &path,
                const EeProgramOptions &options) {
  if (options.overlays.size() >= ee_program_max_images ||
      options.code_captures.size() > 4096 || !options.analysis_steps ||
      options.analysis_steps > ir::max_instruction_count * 32ULL)
    return failure(error(0, "Invalid EE program analysis or image budget"));
  std::vector<detail::EeInputFile> files;
  if (options.iso) {
    auto input = detail::read_iso_ee_files(path);
    if (!input)
      return failure(input.error());
    files = std::move(*input);
  } else {
    auto bytes = support::file_io::read(path);
    if (!bytes)
      return failure(
          ir::IrError{ir::IrErrorKind::io, 0, bytes.error().message});
    files.push_back({path.filename().string(), std::move(*bytes), {}, {}});
  }
  std::uint64_t total = 0;
  for (const auto &f : files)
    total += f.bytes.size();
  for (const auto &overlay : options.overlays) {
    auto bytes = support::file_io::read(overlay.path);
    if (!bytes)
      return failure(
          ir::IrError{ir::IrErrorKind::io, 0, bytes.error().message});
    if (files.size() >= ee_program_max_images ||
        bytes->size() > ir::max_module_bytes - total)
      return failure(error(0, "EE program exceeds the image or byte budget"));
    total += bytes->size();
    files.push_back({"overlay-" + std::to_string(files.size()) + ":" +
                         overlay.path.filename().string(),
                     std::move(*bytes), overlay.load_address, overlay.entries});
  }
  EeProgram program;
  for (auto &file : files) {
    auto image = adapt(std::move(file),
                       static_cast<std::uint32_t>(program.images.size() + 1),
                       options.analysis_steps, program.boundaries);
    if (!image)
      return failure(image.error());
    if (program.images.empty() && !image->module.has_entry)
      return failure(error(0, "The startup EE image has no executable entry"));
    if (program.boundaries.size() > 65536)
      return failure(error(0, "EE discovery boundary budget exhausted"));
    program.images.push_back(std::move(*image));
  }
  if (!options.code_captures.empty()) {
    auto imported = append_ee_code_captures(program, options.code_captures,
                                            options.analysis_steps);
    if (!imported)
      return failure(imported.error());
  }
  return program;
}
Result<std::uint32_t, ir::IrError>
append_ee_code_captures(EeProgram &program,
                        std::span<const std::filesystem::path> paths,
                        std::uint32_t analysis_steps, bool skip_foreign) {
  if (program.images.empty() || paths.size() > 4096)
    return failure(error(0, "Invalid capture import collection or file limit"));
  const auto &startup = program.images.front().module;
  const auto elf_hash = startup.image.elf_hash;
  std::uint64_t total = 0;
  std::uint32_t imported = 0;
  for (const auto &image : program.images)
    total += image.module.image.bytes.size();
  auto mapping = ir::analyze_static_tlb(startup);
  if (!mapping)
    return failure(error(mapping.error().guest_pc, mapping.error().message));
  const auto startup_id = startup.id, startup_pc = startup.entry_pc,
             semantic_profile = startup.semantic_profile_id,
             timing_profile = startup.timing_profile_id;
  for (const auto &path : paths) {
    auto bytes = support::file_io::read(path);
    if (!bytes)
      return failure(error(0, bytes.error().message));
    std::vector<support::EeCodeCapture> captures;
    if (support::is_ee_code_file(*bytes)) {
      auto file = support::parse_ee_code_file(*bytes);
      if (!file)
        return failure(error(0, file.error().message));
      for (const auto &origin : file->origins)
        if (origin.elf_hash == elf_hash && origin.startup_entry == startup_pc &&
            origin.mapping_identity == runtime::mapping_identity(*mapping) &&
            origin.semantic_profile == semantic_profile &&
            origin.timing_profile == timing_profile)
          captures.push_back(support::ee_code_capture(*file, origin));
      if (captures.empty() && !skip_foreign)
        return failure(error(0, "EE code file has no origin for this original "
                                "ELF/mapping/profile"));
    } else {
      auto legacy = support::parse_ee_code_capture(*bytes);
      if (!legacy)
        return failure(error(0, legacy.error().message));
      captures.push_back(std::move(*legacy));
    }
    for (auto &captured : captures) {
      auto *capture = &captured;
      if (capture->elf_hash != elf_hash ||
          capture->startup_entry != startup_pc) {
        if (skip_foreign)
          continue;
        return failure(
            error(0, "EE capture belongs to a different original ELF"));
      }
      if (capture->mapping_identity != runtime::mapping_identity(*mapping) ||
          capture->semantic_profile != semantic_profile ||
          capture->timing_profile != timing_profile) {
        if (skip_foreign)
          continue;
        return failure(
            error(0, "EE capture disagrees with startup mapping/profile"));
      }
      if (capture->truncated)
        program.boundaries.push_back({startup_id, startup_pc,
                                      "EE capture truncated; only "
                                      "retained entries are imported"});
      for (auto &record : capture->records) {
        std::uint32_t offset = 0;
        if (record.stage >= mapping->stages.size())
          return failure(
              error(record.pc, "EE capture has an invalid mapping stage"));
        const auto &ranges = mapping->stages[record.stage].ranges;
        if (reemotion_map_address(ranges.data(), ranges.size(), record.pc,
                                  record.bytes.size(), 1,
                                  &offset) != record.bank ||
            offset != record.offset)
          return failure(
              error(record.pc, "EE capture source placement is invalid"));
        bool duplicate = false;
        for (const auto &existing : program.images) {
          const auto &m = existing.module;
          if (m.has_entry &&
              ((m.image.relocatable && m.entry_pc == 0) ||
               (!m.image.relocatable && m.entry_pc == record.pc)) &&
              m.image.bytes.size() == record.bytes.size() &&
              m.image.regions.size() == 1 &&
              (m.image.relocatable ||
               (m.image.regions[0].guest_start == record.pc &&
                m.image.regions[0].physical_address ==
                    (record.bank == 1 ? record.offset
                                      : 0x70000000U + record.offset))) &&
              support::memory_hash(m.image.bytes) == record.hash) {
            duplicate = true;
            break;
          }
        }
        if (duplicate)
          continue;
        if (program.images.size() >= ee_program_max_images ||
            record.bytes.size() > ir::max_module_bytes - total)
          return failure(
              error(0, "EE capture exceeds the image or byte budget"));
        total += record.bytes.size();
        std::uint32_t id = 1;
        for (const auto &m : program.images) {
          if (m.module.id == UINT32_MAX || m.module.image.id >= UINT32_MAX)
            return failure(
                error(0, "EE capture image identity limit exceeded"));
          id = std::max(id, std::uint32_t(std::max(std::uint64_t(m.module.id),
                                                   m.module.image.id) +
                                          1));
        }
        ir::SourceImage source;
        source.id = id;
        source.elf_hash = elf_hash;
        source.runtime_capture = true;
        source.relocatable = true;
        const auto count = static_cast<std::uint32_t>(record.bytes.size());
        source.bytes = std::move(record.bytes);
        source.regions.push_back({0, count, 0, count, 7, 4, 0});
        const std::array roots{std::uint32_t{0}};
        const auto boundary_begin = program.boundaries.size();
        auto image = discover_ee_image(
            std::move(source), roots,
            {id, capture->semantic_profile, capture->timing_profile, id},
            "capture-" + std::to_string(id), program.boundaries,
            analysis_steps);
        if (!image)
          return failure(image.error());
        if (!image->module.has_entry) {
          const auto reason = program.boundaries.size() > boundary_begin
                                  ? program.boundaries[boundary_begin].message
                                  : "no supported entry atom";
          program.boundaries.resize(boundary_begin);
          if (program.boundaries.size() == 65536)
            return failure(
                error(0, "EE capture discovery boundary budget exhausted"));
          program.boundaries.push_back(
              {startup_id, record.pc,
               "EE capture retained: entry has no compilable prefix: " +
                   reason});
          continue;
        }
        // A standalone snapshot cannot prove the preceding COP0 initialization.
        // Keep such evidence rather than introducing a second mapping plan or
        // making otherwise usable captures fail the complete compilation.
        if (std::any_of(image->module.instructions.begin(),
                        image->module.instructions.end(), [](const auto &i) {
                          return i.opcode == ps2::EeOpcode::TLBWI ||
                                 (i.opcode == ps2::EeOpcode::MTC0 &&
                                  i.operands[1].index == 10);
                        })) {
          program.boundaries.resize(boundary_begin);
          program.boundaries.push_back({startup_id, record.pc,
                                        "EE capture retained: mapping-control "
                                        "snapshots require complete "
                                        "static initialization"});
          if (program.boundaries.size() > 65536)
            return failure(
                error(0, "EE capture discovery boundary budget exhausted"));
          continue;
        }
        if (program.boundaries.size() > 65536)
          return failure(
              error(0, "EE capture discovery boundary budget exhausted"));
        program.images.push_back(std::move(*image));
        ++imported;
      }
    }
  }
  return imported;
}
Result<std::vector<std::filesystem::path>>
find_ee_code_captures(const std::filesystem::path &directory,
                      support::MemoryHash128 elf_hash) {
  const auto folder = directory / "ee";
  std::vector<std::filesystem::path> paths;
  std::error_code ec;
  if (!std::filesystem::exists(folder, ec)) {
    if (ec)
      return failure(Error{ec, "Cannot inspect EE capture directory"});
    return paths;
  }
  std::uint32_t scanned = 0;
  for (std::filesystem::directory_iterator it(folder, ec), end;
       !ec && it != end; it.increment(ec)) {
    const auto path = it->path();
    if (path.extension() != ".ee")
      continue;
    if (++scanned > 4096)
      return failure(Error{{}, "EE capture file limit exceeded"});
    if (it->is_symlink(ec) || !it->is_regular_file(ec))
      return failure(Error{{}, "Invalid EE capture file type"});
    auto data = support::file_io::read(path);
    if (!data)
      return failure(data.error());
    auto file = support::parse_ee_code_file(*data);
    if (!file)
      return failure(file.error());
    if (path.filename() != support::memory_hash_name(file->hash) + ".ee")
      return failure(Error{{}, "EE code filename/source hash mismatch"});
    if (std::any_of(file->origins.begin(), file->origins.end(),
                    [&](const auto &o) { return o.elf_hash == elf_hash; }))
      paths.push_back(path);
  }
  if (ec)
    return failure(Error{ec, "Cannot enumerate EE capture directory"});
  std::sort(paths.begin(), paths.end());
  return paths;
}
} // namespace reemotion::aot
