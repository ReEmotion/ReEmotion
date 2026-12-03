#include "reemotion/loader/host_loader.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/ir/iop_ir.hpp"
#include "reemotion/ps2/vu_block.hpp"
#include "reemotion/support/logger.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <set>
#include <sys/mman.h>
#include <tuple>
#include <unistd.h>

namespace reemotion::runtime {
struct HostPackage::Storage {
  // Native pointers and VU source spans borrow this mapping. Storage ownership
  // stays with HostPackage, including after moves; unloading invalidates both.
  void *mapping = MAP_FAILED;
  std::size_t bytes{};
  std::uint64_t entry{};
  std::uint32_t signature{};
  bool profiling{};
  GuestImage guest;
  std::vector<VuNativeBlock> vu;
  std::vector<HostIopModule> iop;
  std::vector<EeCodeBlock> ee;
  ~Storage() {
    if (mapping != MAP_FAILED) {
      ::munmap(mapping, bytes);
      support::log(support::LogLevel::debug, "loader",
                   "Native package mapping released; bytes={}", bytes);
    }
  }
};
HostPackage::HostPackage(std::unique_ptr<Storage> p) : storage_(std::move(p)) {}
HostPackage::~HostPackage() = default;
HostPackage::HostPackage(HostPackage &&) noexcept = default;
HostPackage &HostPackage::operator=(HostPackage &&) noexcept = default;
const GuestImage &HostPackage::guest_image() const noexcept {
  return storage_->guest;
}
bool HostPackage::has_profiling() const noexcept { return storage_->profiling; }
NativeEntryV1 HostPackage::entry() const noexcept {
  if (storage_->signature != 17)
    return nullptr;
  return reinterpret_cast<NativeEntryV1>(
      static_cast<std::byte *>(storage_->mapping) + storage_->entry);
}
std::uint32_t HostPackage::entry_signature() const noexcept {
  return storage_->signature;
}
std::span<const VuNativeBlock> HostPackage::vu_blocks() const noexcept {
  return storage_->vu;
}
std::span<const HostIopModule> HostPackage::iop_modules() const noexcept {
  return storage_->iop;
}
std::span<const EeCodeBlock> HostPackage::ee_blocks() const noexcept {
  return storage_->ee;
}
const VuNativeBlock *
HostPackage::find_vu_block(std::span<const std::byte> micro, std::uint32_t pc,
                           std::uint32_t profile) const {
  return runtime::find_vu_block(storage_->vu, micro, pc, profile);
}
const char *load_error_name(LoadErrorKind k) noexcept {
  switch (k) {
  case LoadErrorKind::malformed:
    return "malformed";
  case LoadErrorKind::bounds:
    return "bounds";
  case LoadErrorKind::unsupported:
    return "unsupported";
  case LoadErrorKind::binding:
    return "binding";
  case LoadErrorKind::host:
    return "host";
  }
  return "unknown";
}
namespace {
struct Segment {
  std::uint64_t offset, address, files, memory;
  unsigned flags;
};
class Reader {
public:
  std::span<const std::byte> bytes;
  std::vector<Segment> segments;
  LoadError error{};
  bool fail(LoadErrorKind k, std::uint64_t at, std::string message) {
    error = {k, at, std::move(message)};
    return false;
  }
  bool range(std::uint64_t p, std::uint64_t n) const {
    return p <= bytes.size() && n <= bytes.size() - p;
  }
  std::uint64_t get(std::uint64_t p, unsigned n) const {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < n; ++i)
      value |= std::uint64_t(std::to_integer<unsigned char>(bytes[p + i]))
               << (8 * i);
    return value;
  }
  const Segment *segment(std::uint64_t p, std::uint64_t n, unsigned flags,
                         bool file = true) const {
    // Metadata needs initialized file bytes; base fixup targets may also name
    // zero-fill storage. Subtract only after ordering checks to avoid overflow.
    for (const auto &s : segments) {
      auto size = file ? s.files : s.memory;
      if ((s.flags & flags) == flags && p >= s.address &&
          p - s.address <= size && n <= size - (p - s.address))
        return &s;
    }
    return nullptr;
  }
  std::uint64_t offset(std::uint64_t p) const {
    // Callers first establish a file-backed segment. Virtual addresses and
    // input offsets are distinct even when this writer currently aligns them.
    auto *s = segment(p, 0, 0);
    return s->offset + p - s->address;
  }
};
} // namespace
Result<HostPackage, LoadError>
load_host_package(std::span<const std::byte> bytes,
                  const MemoryExports &exports, const HleExports &hle,
                  const Vu0Exports &vu0) {
  support::log(support::LogLevel::info, "loader",
               "Loading host package; bytes={}", bytes.size());
#if !defined(__x86_64__) || !defined(__linux__)
  (void)bytes;
  (void)exports;
  (void)hle;
  (void)vu0;
  return failure(LoadError{LoadErrorKind::unsupported, 0,
                           "Native loading requires Linux x86_64"});
#else
  Reader r{bytes, {}, {}};
  auto fail = [&](LoadErrorKind k, std::uint64_t at,
                  std::string message) -> Result<HostPackage, LoadError> {
    return failure(LoadError{k, at, std::move(message)});
  };
  if (bytes.size() > aot::max_host_file_bytes)
    return fail(LoadErrorKind::bounds, 0, "Package exceeds 256 MiB");
  if (!r.range(0, 64))
    return fail(LoadErrorKind::bounds, 0, "Truncated ELF header");
  if (r.get(0, 4) != 0x464c457f)
    return fail(LoadErrorKind::malformed, 0, "Not an ELF package");
  if (r.get(4, 1) != 2 || r.get(5, 1) != 1 || r.get(6, 1) != 1 || r.get(7, 1) ||
      r.get(8, 1) || r.get(16, 2) != 3 || r.get(18, 2) != 62 ||
      r.get(20, 4) != 1 || r.get(48, 4) || r.get(52, 2) != 64 ||
      r.get(54, 2) != 56)
    return fail(LoadErrorKind::unsupported, 4,
                "Requires ReEmotion little-endian x86_64 ET_DYN");
  for (unsigned i = 9; i < 16; ++i)
    if (r.get(i, 1))
      return fail(LoadErrorKind::malformed, i,
                  "Nonzero ELF identification padding");
  const auto ph = r.get(32, 8), count = r.get(56, 2), native = r.get(24, 8);
  if (count != 5 || ph != 64 || !r.range(ph, count * 56))
    return fail(LoadErrorKind::malformed, 32,
                "Container3 requires five program headers");
  std::uint64_t note = 0, note_bytes = 0, mapping_bytes = 0,
                mapping_alignment = 4096;
  // Validate the load map independently of section headers. Runtime discovers
  // contracts from the note/manifest, never from optional inspection symbols.
  bool stack = false;
  for (unsigned i = 0; i < count; ++i) {
    auto p = ph + i * 56, type = r.get(p, 4), flags = r.get(p + 4, 4),
         off = r.get(p + 8, 8), address = r.get(p + 16, 8);
    auto files = r.get(p + 32, 8), memory = r.get(p + 40, 8),
         align = r.get(p + 48, 8);
    if (!r.range(off, files) || files > memory ||
        address > aot::max_host_file_bytes ||
        memory > aot::max_host_file_bytes - address)
      return fail(LoadErrorKind::bounds, p,
                  "Program segment exceeds file or mapping limit");
    if (r.get(p + 24, 8) != address)
      return fail(LoadErrorKind::malformed, p + 24,
                  "Container segment physical/virtual address mismatch");
    if (type == 1) {
      if ((flags != 4 && flags != 5 && flags != 6) || !memory || align < 4096 ||
          (align & (align - 1)) || align > aot::max_host_file_bytes ||
          (address % 4096) || (off % align) != (address % align))
        return fail(LoadErrorKind::malformed, p,
                    "Invalid load permissions or page layout");
      r.segments.push_back(
          {off, address, files, memory, static_cast<unsigned>(flags)});
      mapping_bytes = std::max(mapping_bytes, address + memory);
      mapping_alignment = std::max(mapping_alignment, align);
    } else if (type == 4) {
      if (note_bytes || files != 56 || flags != 4 || align != 4)
        return fail(LoadErrorKind::malformed, p,
                    "Invalid package note segment");
      note = off;
      note_bytes = files;
    } else if (type == 0x6474e551) {
      if (stack || files || memory || flags != 6)
        return fail(LoadErrorKind::malformed, p,
                    "Invalid non-executable stack declaration");
      stack = true;
    } else
      return fail(LoadErrorKind::unsupported, p,
                  "Dynamic/interpreter/unknown program segment is unsupported");
  }
  if (r.segments.size() != 3 || !stack || !note_bytes)
    return fail(LoadErrorKind::malformed, 64,
                "Missing load segments, note or stack declaration");
  std::sort(r.segments.begin(), r.segments.end(),
            [](const auto &a, const auto &b) { return a.address < b.address; });
  constexpr std::array<unsigned, 3> permissions{4, 5, 6};
  // Starts are already page-aligned, so ordered byte extents also rule out
  // shared permission pages. Each bank must have its expected protection class.
  for (unsigned i = 0; i < 3; ++i) {
    auto &s = r.segments[i];
    if (s.flags != permissions[i] ||
        (i && r.segments[i - 1].address + r.segments[i - 1].memory > s.address))
      return fail(LoadErrorKind::malformed, s.offset,
                  "Load segments overlap or violate RO/RX/RW order");
  }
  if (r.get(note, 4) != 10 || r.get(note + 4, 4) != 32 ||
      r.get(note + 8, 4) != aot::package_note_type ||
      std::memcmp(bytes.data() + note + 12, "ReEmotion\0", 10) ||
      r.get(note + 22, 2) || r.get(note + 24, 8) != 0x0000474b504d4552ULL ||
      r.get(note + 36, 4) != 32)
    return fail(LoadErrorKind::unsupported, note,
                "Invalid native container package note");
  if (r.get(note + 32, 4) != aot::package_protocol)
    return fail(LoadErrorKind::unsupported, note + 32,
                "Unsupported container protocol " +
                    std::to_string(r.get(note + 32, 2)) + "." +
                    std::to_string(r.get(note + 34, 2)) +
                    "; loader supports 3.29");
  if (r.get(note + 48, 8) != aot::package_manifest_bytes)
    return fail(LoadErrorKind::unsupported, note + 48,
                "Incompatible manifest size " +
                    std::to_string(r.get(note + 48, 8)) +
                    "; loader requires container3.29 manifest248");
  const auto manifest_va = r.get(note + 40, 8);
  auto *ms = r.segment(manifest_va, aot::package_manifest_bytes, 4);
  if (!ms || ms->flags != 4)
    return fail(LoadErrorKind::bounds, manifest_va,
                "Manifest must be file-backed read-only data");
  const auto m = r.offset(manifest_va);
  // Versions identify exact contracts, including minor revisions. Rejection
  // happens before native mapping or interpreter fallback; see doc/host-elf.md.
  if (r.get(m, 8) != 0x004b4e494c4d4552ULL ||
      r.get(m + 8, 4) != r.get(note + 32, 4) ||
      r.get(m + 12, 4) != aot::package_manifest_bytes ||
      r.get(m + 16, 4) != 2 || (r.get(m + 20, 4) != 17) ||
      r.get(m + 24, 4) != REEMOTION_EE_CONTEXT_LAYOUT ||
      r.get(m + 28, 4) != REEMOTION_MEMORY_VIEW_LAYOUT ||
      r.get(m + 120, 4) != 1 || r.get(m + 124, 4) != 1 ||
      r.get(m + 140, 4) != 16)
    return fail(
        LoadErrorKind::unsupported, m,
        "Incompatible container contract; loader requires "
        "container3.29/manifest248/host2-AVX2/native17/machine5/context1/"
        "memory3/flags1/"
        "numeric-registry1/fixup-stride16; encountered version=" +
            std::to_string(r.get(m + 8, 2)) + "." +
            std::to_string(r.get(m + 10, 2)) +
            " manifest=" + std::to_string(r.get(m + 12, 4)) +
            " host=" + std::to_string(r.get(m + 16, 4)) +
            " native=" + std::to_string(r.get(m + 20, 4)) +
            " context=" + std::to_string(r.get(m + 24, 4)) +
            " memory=" + std::to_string(r.get(m + 28, 4)) +
            " flags=" + std::to_string(r.get(m + 120, 4)) +
            " registry=" + std::to_string(r.get(m + 124, 4)) +
            " fixup-stride=" + std::to_string(r.get(m + 140, 4)));
  // Clang's feature query also requires OS-enabled AVX register state. Reject
  // before mapping/entry instead of letting guest-native code raise SIGILL.
  if (!__builtin_cpu_supports("avx2"))
    return fail(LoadErrorKind::unsupported, m + 16,
                "Host profile2 requires AVX2 and OS-enabled AVX state");
  const auto entry_size = r.get(m + 48, 8), guest_va = r.get(m + 56, 8),
             guest_bytes = r.get(m + 64, 8);
  const auto imports = r.get(m + 72, 8), import_count = r.get(m + 80, 4),
             slots = r.get(m + 88, 8), slot_bytes = r.get(m + 96, 8);
  const auto names = r.get(m + 104, 8), name_bytes = r.get(m + 112, 8),
             fixes = r.get(m + 128, 8), fix_count = r.get(m + 136, 4);
  auto read_only = [&](std::uint64_t va, std::uint64_t size) {
    auto *s = r.segment(va, size, 4);
    return s && s->flags == 4;
  };
  struct IopRecord {
    std::uint32_t id, entry;
    std::uint64_t image, bytes, native, size;
  };
  std::vector<IopRecord> iop_records;
  const auto ee_va = r.get(m + 224, 8), ee_count = r.get(m + 232, 4);
  if (ee_count > (1U << 20) || r.get(m + 236, 4) != 48 || r.get(m + 240, 8) ||
      !read_only(ee_va, ee_count * 48))
    return fail(LoadErrorKind::bounds, m + 224, "Invalid EE code directory");
  for (uint64_t i = 0; i < ee_count; ++i) {
    const auto at = r.offset(ee_va) + i * 48;
    const auto pc = r.get(at + 4, 4), count = r.get(at + 20, 4),
               source = r.get(at + 24, 8);
    const auto code = r.get(at + 32, 8), size = r.get(at + 40, 8);
    if (!r.get(at, 4) || (pc & 3) || !count || (count & 3) ||
        pc + count > (1ULL << 32) ||
        (r.get(at + 12, 4) != 1 && r.get(at + 12, 4) != 0x10001) ||
        (r.get(at + 12, 4) == 0x10001 && pc >= count) ||
        !read_only(source, count) || !size || !r.segment(code, size, 5) ||
        r.segment(code, size, 5)->flags != 5 ||
        guest_crc32c(bytes.subspan(r.offset(source), count)) !=
            r.get(at + 16, 4))
      return fail(LoadErrorKind::malformed, at,
                  "Invalid EE code source, fingerprint or native range");
  }
  const auto iop_va = r.get(m + 208, 8), iop_count = r.get(m + 216, 4);
  if (iop_count > 64 || r.get(m + 220, 4) != 40 ||
      !read_only(iop_va, iop_count * 40))
    return fail(LoadErrorKind::bounds, m + 208,
                "Invalid IOP directory; loader requires stride40");
  for (unsigned j = 0; j < iop_count; ++j) {
    const auto at = r.offset(iop_va) + j * 40;
    IopRecord record{static_cast<unsigned>(r.get(at, 4)),
                     static_cast<unsigned>(r.get(at + 4, 4)),
                     r.get(at + 8, 8),
                     r.get(at + 16, 8),
                     r.get(at + 24, 8),
                     r.get(at + 32, 8)};
    auto *code = r.segment(record.native, record.size, 5);
    if (!record.id || !record.bytes || !record.size ||
        !read_only(record.image, record.bytes) || !code || code->flags != 5 ||
        std::any_of(iop_records.begin(), iop_records.end(),
                    [&](auto &v) { return v.id == record.id; }))
      return fail(LoadErrorKind::bounds, at,
                  "Invalid IOP image/native ranges or duplicate identity");
    auto image =
        iop::parse_image(bytes.subspan(r.offset(record.image), record.bytes));
    if (!image || image->source.empty() || image->id != record.id ||
        image->entry != record.entry)
      return fail(LoadErrorKind::malformed, at,
                  "Invalid IOP relocatable image layout2 or entry");
    iop_records.push_back(record);
  }
  auto *es = r.segment(native, entry_size, 5);
  if (!entry_size || !es || es->flags != 5 || native != r.get(m + 40, 8) ||
      !read_only(guest_va, guest_bytes) ||
      import_count > runtime_imports.size() || r.get(m + 84, 4) != 64 ||
      !read_only(imports, import_count * 64) || !name_bytes ||
      !read_only(names, name_bytes) || fix_count > (1U << 20) ||
      !read_only(fixes, fix_count * 16) || (slots % 4096) || (slot_bytes % 8) ||
      slot_bytes > (1U << 23) || !r.segment(slots, slot_bytes, 6))
    return fail(LoadErrorKind::bounds, m,
                "Invalid manifest ranges or entry permissions");
  auto guest =
      parse_guest_image(bytes.subspan(r.offset(guest_va), guest_bytes));
  if (!guest)
    return fail(LoadErrorKind::malformed, guest_va + guest.error().offset,
                "Guest initialization: " + guest.error().message);
  if (guest->id != r.get(m + 32, 4) || guest->entry_pc != r.get(m + 36, 4) ||
      guest->semantic_profile_id != r.get(m + 144, 4) ||
      guest->timing_profile_id != r.get(m + 148, 4) ||
      guest->required_features != r.get(m + 152, 8))
    return fail(LoadErrorKind::unsupported, m,
                "Manifest and guest initialization bindings disagree");
  // Mapping phases belong to the accepted initialization description. A
  // catalogue cannot invent another phase, even when its source CRC is valid.
  std::set<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>> ee_keys;
  for (std::uint64_t i = 0; i < ee_count; ++i) {
    const auto at = r.offset(ee_va) + i * 48;
    const auto image = static_cast<std::uint32_t>(r.get(at, 4));
    const auto pc = static_cast<std::uint32_t>(r.get(at + 4, 4));
    const auto stage = static_cast<std::uint32_t>(r.get(at + 8, 4));
    if (stage >= guest->mapping.stages.size() ||
        !ee_keys.emplace(image, pc, stage).second)
      return fail(LoadErrorKind::malformed, at,
                  "Invalid EE mapping stage or duplicate image/PC/stage");
    const auto count = r.get(at + 20, 4);
    const auto &ranges = guest->mapping.stages[stage].ranges;
    const bool executable =
        std::any_of(ranges.begin(), ranges.end(), [&](const auto &range) {
          return (range.bank == 1 || range.bank == 2) && (range.flags & 1) &&
                 pc >= range.address &&
                 std::uint64_t(pc - range.address) + count <= range.length;
        });
    if (!executable && r.get(at + 12, 4) != 0x10001)
      return fail(LoadErrorKind::malformed, at,
                  "EE source is outside executable RAM/scratchpad mapping");
  }
  const auto vu_va = r.get(m + 160, 8), vu_count = r.get(m + 168, 4),
             vu_source = r.get(m + 176, 8), vu_bytes = r.get(m + 184, 8);
  if (vu_count > (1U << 20) || r.get(m + 172, 4) != 40 ||
      !read_only(vu_va, vu_count * 40) || !read_only(vu_source, vu_bytes) ||
      r.get(m + 192, 4) != REEMOTION_VU_STATE_LAYOUT ||
      r.get(m + 196, 4) != REEMOTION_VU_DIRECTORY_LAYOUT ||
      r.get(m + 200, 4) != 1 || r.get(m + 204, 4))
    return fail(LoadErrorKind::unsupported, m + 160,
                "Invalid VU directory or unsupported "
                "state7/directory2/signature9(VU0),25(VU1)/profile1 contract");
  struct VuRecord {
    std::uint32_t pc, crc, unit;
    std::uint64_t source, size, native, code;
  };
  std::vector<VuRecord> vu_records;
  // Validate the complete catalogue before constructing borrowed native spans.
  // Several byte versions at one PC are valid; duplicate full sources are not.
  for (unsigned i = 0; i < vu_count; ++i) {
    auto at = r.offset(vu_va) + i * 40;
    auto pc = r.get(at, 4), count = r.get(at + 4, 4), crc = r.get(at + 8, 4),
         source = r.get(at + 16, 8), entry = r.get(at + 24, 8),
         code = r.get(at + 32, 8);
    const auto unit = r.get(at + 12, 4);
    const auto capacity =
        unit ? REEMOTION_VU1_MEMORY_BYTES : REEMOTION_VU0_MEMORY_BYTES;
    if (unit > 1 || pc > capacity - 8 || (pc & 7) || !count || count % 8 ||
        count > capacity - pc || source < vu_source ||
        source - vu_source > vu_bytes ||
        count > vu_bytes - (source - vu_source) || !code ||
        !r.segment(entry, code, 5) || r.segment(entry, code, 5)->flags != 5)
      return fail(LoadErrorKind::bounds, at,
                  "Invalid VU block source/code range or permissions");
    auto expected = bytes.subspan(r.offset(source), count);
    if (ps2::vu_crc32c(expected) != crc)
      return fail(LoadErrorKind::malformed, at, "VU block CRC32C mismatch");
    if (std::any_of(vu_records.begin(), vu_records.end(), [&](const auto &b) {
          return b.unit == unit && b.pc == pc && b.size == count &&
                 std::equal(expected.begin(), expected.end(),
                            bytes.begin() + r.offset(b.source));
        }))
      return fail(LoadErrorKind::malformed, at, "Duplicate VU block candidate");
    vu_records.push_back(
        {static_cast<std::uint32_t>(pc), static_cast<std::uint32_t>(crc),
         static_cast<std::uint32_t>(unit), source, count, entry, code});
  }
  struct Binding {
    std::uint64_t slot, value;
  };
  std::vector<Binding> bound;
  std::set<std::uint64_t> used;
  std::set<std::string_view> used_names;
  auto slot_ok = [&](std::uint64_t address) {
    // Imported and package-local bindings share one uniqueness set. Requiring
    // initially zero slots prevents hidden prebound addresses in the package.
    return address >= slots && address - slots <= slot_bytes &&
           8 <= slot_bytes - (address - slots) && !(address & 7) &&
           used.insert(address).second && r.get(r.offset(address), 8) == 0;
  };
  const auto nameoff = r.offset(names);
  // Imports resolve only against the explicit contract/export registry. Names
  // never request a lookup from libc or the host process's dynamic symbols.
  if (r.get(nameoff, 1))
    return fail(LoadErrorKind::malformed, names,
                "Import names require initial NUL");
  for (unsigned i = 0; i < import_count; ++i) {
    const auto at = r.offset(imports) + i * 64, n = r.get(at, 4),
               slot = r.get(at + 24, 8), thunk = r.get(at + 32, 8);
    if (n >= name_bytes)
      return fail(LoadErrorKind::bounds, at, "Import name outside table");
    auto *first = reinterpret_cast<const char *>(bytes.data() + nameoff + n);
    auto *last =
        static_cast<const char *>(std::memchr(first, 0, name_bytes - n));
    if (!last)
      return fail(LoadErrorKind::malformed, at, "Unterminated import name");
    const std::string_view name(first, last - first);
    auto contract = std::find_if(runtime_imports.begin(), runtime_imports.end(),
                                 [&](const auto &c) { return c.name == name; });
    if (contract == runtime_imports.end() || !used_names.insert(name).second)
      return fail(LoadErrorKind::binding, at,
                  "Unknown or repeated Runtime import");
    const auto &c = *contract;
    if (r.get(at + 4, 4) != c.signature || r.get(at + 8, 4) != c.abi_version ||
        r.get(at + 12, 4) != c.view_layout ||
        r.get(at + 16, 4) != c.context_layout || r.get(at + 20, 4) != 1 ||
        r.get(at + 40, 8) != c.provider_contract ||
        r.get(at + 48, 4) != c.input_bytes ||
        r.get(at + 52, 4) != c.output_bytes || r.get(at + 56, 8) ||
        !slot_ok(slot) || !r.segment(thunk, 6, 5))
      return fail(LoadErrorKind::binding, at,
                  "Runtime import contract, slot or thunk mismatch for " +
                      std::string(name) + "; encountered signature=" +
                      std::to_string(r.get(at + 4, 4)) +
                      " ABI=" + std::to_string(r.get(at + 8, 4)) +
                      " memory-layout=" + std::to_string(r.get(at + 12, 4)) +
                      " input-bytes=" + std::to_string(r.get(at + 48, 4)) +
                      "; supported signature=" + std::to_string(c.signature) +
                      " ABI=" + std::to_string(c.abi_version) +
                      " memory-layout=" + std::to_string(c.view_layout) +
                      " input-bytes=" + std::to_string(c.input_bytes));
    auto t = r.offset(thunk);
    // The six-byte RIP-relative indirect jump must name its declared slot.
    // Accepting only the name/contract would leave a malformed code reference.
    const auto displacement = r.get(t + 2, 4);
    const auto signed_displacement =
        std::int64_t(displacement ^ 0x80000000ULL) - 0x80000000LL;
    if (r.get(t, 2) != 0x25ff ||
        std::int64_t(thunk + 6) + signed_displacement != std::int64_t(slot))
      return fail(LoadErrorKind::malformed, t,
                  "Import thunk does not reference its binding slot");
    auto value =
        c.signature == 5    ? reinterpret_cast<std::uintptr_t>(exports.read)
        : c.signature == 6  ? reinterpret_cast<std::uintptr_t>(exports.write)
        : c.signature == 8  ? reinterpret_cast<std::uintptr_t>(hle.syscall)
        : c.signature == 10 ? reinterpret_cast<std::uintptr_t>(vu0.start)
        : c.signature == 11 ? reinterpret_cast<std::uintptr_t>(vu0.read)
        : c.signature == 12 ? reinterpret_cast<std::uintptr_t>(vu0.write)
        : c.signature == 13 ? reinterpret_cast<std::uintptr_t>(vu0.vector_read)
        : c.signature == 14 ? reinterpret_cast<std::uintptr_t>(vu0.vector_write)
        : c.signature == 15 ? reinterpret_cast<std::uintptr_t>(vu0.macro)
        : c.signature == 18 ? reinterpret_cast<std::uintptr_t>(exports.clock)
        : c.signature == 23 ? reinterpret_cast<std::uintptr_t>(hle.interrupt)
        : c.signature == 29 ? reinterpret_cast<std::uintptr_t>(hle.intc_wait)
        : c.signature == 30 ? reinterpret_cast<std::uintptr_t>(hle.poll_wait)
        : c.signature == 27
            ? reinterpret_cast<std::uintptr_t>(reemotion_profile_begin_v1)
        : c.signature == 28
            ? reinterpret_cast<std::uintptr_t>(reemotion_profile_end_v1)
            : 0;
    // Direct names select typed members even when several share an arity ABI.
#define REEMOTION_HLE_SERVICE(selector, service, count)                        \
  if (name == "reemotion_hle_" #service "_v1")                                 \
    value = reinterpret_cast<std::uintptr_t>(hle.service);
#include "reemotion/runtime/hle_services.def"
#undef REEMOTION_HLE_SERVICE
    if (!value)
      return fail(LoadErrorKind::binding, at,
                  "Required Runtime export is unavailable: " +
                      std::string(name));
    support::log(support::LogLevel::debug, "loader", "Binding import {}", name);
    bound.push_back({slot, value});
  }
  for (unsigned i = 0; i < fix_count; ++i) {
    // Package-local slot contents are relative addresses until mapping is
    // known; imported slots instead contain explicit provider addresses
    // supplied above.
    const auto at = r.offset(fixes) + i * 16, slot = r.get(at, 8),
               target = r.get(at + 8, 8);
    if (!slot_ok(slot) || !r.segment(target, 1, 0, false))
      return fail(LoadErrorKind::bounds, at,
                  "Invalid or duplicate package-local base fixup");
    bound.push_back({slot, target});
  }
  if (bound.size() != slot_bytes / 8)
    return fail(LoadErrorKind::malformed, slots,
                "Every binding slot must be described exactly once");
  // Validate all exports before reserving memory. A missing provider must not
  // leave a partially usable entry or defer symbol resolution until execution.
  if (::sysconf(_SC_PAGESIZE) != 4096)
    return fail(LoadErrorKind::unsupported, 0,
                "Container3 requires 4 KiB host pages");
  auto storage = std::make_unique<HostPackage::Storage>();
  // Validation/binding precede mapping publication. Storage owns every mapped
  // byte and unwinds failed initialization without exposing a callable entry.
  storage->profiling = used_names.contains("reemotion_profile_begin_v1") ||
                       used_names.contains("reemotion_profile_end_v1");
  storage->signature = static_cast<std::uint32_t>(r.get(m + 20, 4));
  storage->bytes = (mapping_bytes + 4095) & ~std::size_t(4095);
  const auto reserve_bytes = storage->bytes + mapping_alignment;
  // Over-reserve to satisfy the strongest input alignment at an arbitrary ASLR
  // address. Trim whole pages; untouched gaps remain inaccessible PROT_NONE.
  void *reserve = ::mmap(nullptr, reserve_bytes, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (reserve == MAP_FAILED)
    return fail(LoadErrorKind::host, 0, "Cannot reserve native mapping");
  const auto raw = reinterpret_cast<std::uintptr_t>(reserve);
  const auto aligned = (raw + mapping_alignment - 1) & ~(mapping_alignment - 1);
  const auto prefix = aligned - raw,
             suffix = reserve_bytes - prefix - storage->bytes;
  if (prefix)
    ::munmap(reserve, prefix);
  if (suffix)
    ::munmap(reinterpret_cast<void *>(aligned + storage->bytes), suffix);
  storage->mapping = reinterpret_cast<void *>(aligned);
  auto *base = static_cast<std::byte *>(storage->mapping);
  // Temporarily allow writes for copying and slot fixups, then seal final
  // permissions below. No guest code runs while initialization permissions
  // apply.
  for (const auto &s : r.segments) {
    auto pages = (s.memory + 4095) & ~std::uint64_t(4095);
    if (::mprotect(base + s.address, pages, PROT_READ | PROT_WRITE))
      return fail(LoadErrorKind::host, s.address,
                  "Cannot initialize native segment");
    std::memcpy(base + s.address, bytes.data() + s.offset, s.files);
  }
  for (unsigned i = 0; i < bound.size(); ++i) {
    // Imported values already name process functions. Only the following
    // package-local values receive the mapping base; code stays RIP-relative.
    auto value = bound[i].value;
    if (i >= import_count)
      value += reinterpret_cast<std::uintptr_t>(base);
    std::memcpy(base + bound[i].slot, &value, 8);
  }
  for (const auto &s : r.segments) {
    int protection = PROT_READ | ((s.flags & 1) ? PROT_EXEC : 0) |
                     ((s.flags & 2) ? PROT_WRITE : 0);
    if (::mprotect(base + s.address, (s.memory + 4095) & ~std::uint64_t(4095),
                   protection))
      return fail(LoadErrorKind::host, s.address,
                  "Cannot seal native segment permissions");
  }
  if (slot_bytes &&
      ::mprotect(base + slots, (slot_bytes + 4095) & ~std::uint64_t(4095),
                 PROT_READ))
    return fail(LoadErrorKind::host, slots,
                "Cannot seal Runtime binding slots");
  // Directory spans and native pointers borrow this mapping. Publish them
  // only after permissions are final; moving HostPackage preserves the base.
  for (const auto &v : vu_records)
    storage->vu.push_back(
        {v.pc, v.crc, 1, std::span<const std::byte>(base + v.source, v.size),
         v.unit ? nullptr : reinterpret_cast<VuNativeEntryV7>(base + v.native),
         v.code, static_cast<ps2::VuUnit>(v.unit),
         v.unit ? reinterpret_cast<Vu1NativeEntryV7>(base + v.native)
                : nullptr});
  for (const auto &v : iop_records)
    storage->iop.push_back(
        {v.id,
         v.entry,
         {base + v.image, v.bytes},
         {base + v.native, v.size},
         {base + v.image + 20, v.bytes - 20},
         reinterpret_cast<ReEmotionIopNativeV1>(base + v.native)});
  for (uint64_t i = 0; i < ee_count; ++i) {
    const auto at = r.offset(ee_va) + i * 48;
    storage->ee.push_back(
        {static_cast<uint32_t>(r.get(at, 4)),
         static_cast<uint32_t>(r.get(at + 4, 4)),
         static_cast<uint32_t>(r.get(at + 8, 4)),
         CodeFingerprint::crc32c,
         static_cast<uint32_t>(r.get(at + 16, 4)),
         {base + r.get(at + 24, 8), static_cast<size_t>(r.get(at + 20, 4))},
         r.get(at + 12, 4) == 1
             ? reinterpret_cast<EeNativeEntry>(base + r.get(at + 32, 8))
             : nullptr,
         r.get(at + 12, 4) == 0x10001,
         r.get(at + 12, 4) == 0x10001
             ? reinterpret_cast<EeRelativeNativeEntry>(base + r.get(at + 32, 8))
             : nullptr});
  }
  storage->entry = native;
  // Reparse mapped bytes so the payload borrows the package, never caller
  // input.
  auto mapped_guest = parse_guest_image(
      {base + guest_va, static_cast<std::size_t>(guest_bytes)});
  if (!mapped_guest)
    return fail(LoadErrorKind::malformed, guest_va,
                mapped_guest.error().message);
  storage->guest = std::move(*mapped_guest);
  support::log(support::LogLevel::info, "loader",
               "Package loaded; module={} guest_entry={:#x} native_entry={:#x} "
               "imports={} vu_blocks={}",
               storage->guest.id, storage->guest.entry_pc, native, import_count,
               storage->vu.size());
  return HostPackage(std::move(storage));
#endif
}
} // namespace reemotion::runtime
