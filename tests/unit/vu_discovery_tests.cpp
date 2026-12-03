#include "reemotion/aot/vu_discovery.hpp"
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>

namespace {
using namespace reemotion;
void append(std::vector<std::byte> &bytes, std::uint32_t word) {
  for (unsigned i = 0; i < 4; ++i)
    bytes.push_back(std::byte((word >> (i * 8)) & 255));
}
ir::Module image(std::vector<std::uint32_t> words,
                 std::uint32_t base = 0x1000) {
  ir::SourceImage source;
  for (auto word : words)
    append(source.bytes, word);
  const auto size = static_cast<unsigned>(source.bytes.size());
  source.regions.push_back({base, size, 0, size, 7, 4, base});
  for (auto word : {0x8000033cU, 0x400002ffU, 0x8000033cU, 0x000002ffU})
    append(source.bytes, word);
  source.regions.push_back({0x3000, 16, size, 16, 6, 4, 0x3000});
  const ir::CodeRange range{base, size};
  auto module = ir::lift_image(std::move(source), base, std::span(&range, 1));
  REQUIRE(module);
  return *module;
}
std::vector<std::uint32_t> copy_words(unsigned destination = 0x1100) {
  return {
      0x3c010000U | destination,
      0x3c020000,
      0x34423000, // r2=source 0x3000
      0x8c430000,
      0xac230000,
      0x8c430004,
      0xac230004,
      0x8c430008,
      0xac230008,
      0x8c43000c,
      0xac23000c,
  };
}
ir::Module upload(std::vector<std::uint32_t> suffix = {0x4a000038},
                  unsigned destination = 0x1100) {
  auto words = copy_words(destination);
  words.insert(words.end(), suffix.begin(), suffix.end());
  return image(std::move(words));
}
} // namespace

TEST_CASE(
    "VU upload discovery owns byte snapshots, upload xrefs and E delay slots") {
  auto module = upload();
  auto wire = ir::serialize_module(module);
  REQUIRE(wire);
  auto independent = ir::parse_module(*wire);
  REQUIRE(independent);
  auto report = aot::discover_vu0_programs(*independent);
  REQUIRE(report);
  REQUIRE(report->calls.size() == 1);
  CHECK(report->calls[0].resolved);
  CHECK(report->calls[0].predecessors == std::vector<std::uint32_t>{0x1028});
  REQUIRE(report->programs.size() == 1);
  const auto &program = report->programs[0];
  CHECK(program.micro_entry == 0);
  CHECK(program.bytes == std::vector<std::byte>(module.image.bytes.end() - 16,
                                                module.image.bytes.end()));
  CHECK(program.digest == ir::source_digest(program.bytes));
  CHECK(program.upload_pcs ==
        std::vector<std::uint32_t>{0x1010, 0x1018, 0x1020, 0x1028});
  CHECK(aot::format_vu_discovery(*report).find("vu0.call") !=
        std::string::npos);
}

TEST_CASE(
    "VU upload discovery finds every call even after the first invocation") {
  auto report = aot::discover_vu0_programs(upload({0x4a000038, 0x4a000038}));
  REQUIRE(report);
  REQUIRE(report->calls.size() == 2);
  CHECK(report->calls[0].resolved);
  CHECK(report->calls[1].resolved);
  REQUIRE(report->programs.size() == 2);
  CHECK(report->programs[0].bytes == report->programs[1].bytes);
  CHECK(report->programs[0].call_pc != report->programs[1].call_pc);
}
TEST_CASE("EE macros preserve uploaded microcode and invalidate unknown data "
          "stores") {
  auto known =
      aot::discover_vu0_programs(upload({0x4be208ec, 0x4a0208f0, 0x4b441b7d,
                                         0x4b2533ff, 0x4be20b7f, 0x4a000038}));
  REQUIRE(known);
  REQUIRE(known->programs.size() == 1);
  CHECK(known->calls[0].resolved);
  // Read a previously known DataMem value back into the VCALLMSR selector.
  // Macro stores do not expose their unknown VI/VF operands to analysis.
  for (auto macro : {0x4b441b7du, 0x4b2533ffu, 0x4be20b7fu}) {
    auto changed = aot::discover_vu0_programs(
        upload({0x3c051100, 0x34a54000, 0xaca00000, macro, 0x8ca40000,
                0x48c4d800, 0x4a00d839}));
    REQUIRE(changed);
    CHECK(changed->programs.empty());
    CHECK_FALSE(changed->calls[0].resolved);
    CHECK(std::any_of(changed->boundaries.begin(), changed->boundaries.end(),
                      [](const auto &b) {
                        return b.message.find("CMSAR0 entry is unknown") !=
                               std::string::npos;
                      }));
  }
}

TEST_CASE("VU call analysis preserves bounded per-call budgets") {
  auto module = upload(std::vector<std::uint32_t>(8, 0x4a000038));
  for (unsigned limit : {65536U, 32U, 4U}) {
    aot::VuDiscoveryOptions options;
    options.max_instructions = limit;
    auto a = aot::discover_vu0_programs(module, options);
    REQUIRE(a);
    CHECK(a->calls.size() == 8);
    CHECK(a->analyzed_instructions <= limit);
    if (limit == 65536)
      CHECK(a->programs.size() == 8);
  }
}

TEST_CASE(
    "VU0 register starts resolve CMSAR0 without assuming its reset value") {
  auto known = aot::discover_vu0_programs(
      upload({0x34040000, 0x48c4d800, 0, 0, 0x4a00d839}));
  REQUIRE(known);
  REQUIRE(known->programs.size() == 1);
  REQUIRE(known->calls.size() == 1);
  CHECK(known->calls[0].register_entry);
  CHECK(known->calls[0].resolved);
  CHECK(known->calls[0].entry_candidates == std::vector<std::uint32_t>{0});
  auto preserved = aot::discover_vu0_programs(
      upload({0x34040000, 0x48c4d800, 0x34040002, 0x48c4e000, 0x4a00d839}));
  REQUIRE(preserved);
  REQUIRE(preserved->programs.size() == 1);
  CHECK(preserved->calls[0].resolved);
  for (auto suffix :
       {std::vector<std::uint32_t>{0x4a00d839},
        std::vector<std::uint32_t>{0x48c4d800, 0x4a00d839},
        std::vector<std::uint32_t>{0x34040002, 0x48c4e000, 0x4a00d839}}) {
    auto unknown = aot::discover_vu0_programs(upload(suffix));
    REQUIRE(unknown);
    REQUIRE(unknown->calls.size() == 1);
    CHECK_FALSE(unknown->calls[0].resolved);
    CHECK(unknown->programs.empty());
    CHECK_FALSE(unknown->boundaries.empty());
  }
}

TEST_CASE(
    "VU0 starts in executed EE slots capture upload state and exact call PC") {
  for (auto word : {0x4a000038U, 0x4a00d839U}) {
    for (auto branch : {0x10000001U, 0x50000001U, 0x54000001U}) {
      auto report = aot::discover_vu0_programs(
          upload({0x34040000, 0x48c4d800, branch, word, 0}));
      REQUIRE(report);
      REQUIRE(report->calls.size() == 1);
      if (branch == 0x54000001) {
        CHECK_FALSE(report->calls[0].resolved);
        CHECK(report->programs.empty());
      } else {
        REQUIRE(report->programs.size() == 1);
        CHECK(report->calls[0].resolved);
        CHECK(report->programs[0].call_pc == 0x1038);
        CHECK(report->programs[0].micro_entry == 0);
      }
    }
  }
  auto repeated =
      aot::discover_vu0_programs(upload({0x10000001, 0x4a000038, 0x4a000038}));
  REQUIRE(repeated);
  CHECK(repeated->programs.size() == 2);
}
TEST_CASE("VU0 quadword uploads preserve both GPR halves and round the "
          "effective address") {
  // LQ r3,3(r2); low-half write retains the loaded upper E-slot instruction.
  auto module = image(
      {0x3c011100, 0x34023000, 0x78430003, 0x64630000, 0x7c230007, 0x4a000038});
  auto report = aot::discover_vu0_programs(module);
  REQUIRE(report);
  REQUIRE(report->programs.size() == 1);
  CHECK(report->programs[0].bytes ==
        std::vector<std::byte>(module.image.bytes.end() - 16,
                               module.image.bytes.end()));
  CHECK(report->programs[0].upload_pcs == std::vector<std::uint32_t>{0x1010});
  // Merely writing a low64 constant must not invent a known high64.
  auto unknown = aot::discover_vu0_programs(
      image({0x3c011100, 0x34033000, 0x7c230000, 0x4a000038}));
  REQUIRE(unknown);
  CHECK(unknown->programs.empty());
}

TEST_CASE(
    "Resolved JALR xrefs reach a VU call outside the initial reverse CFG") {
  std::vector<std::uint32_t> words{0x34021040, 0x0040f809, 0x34020000,
                                   0x08000403, 0};
  words.resize(16, 0);
  auto copy = copy_words();
  words.insert(words.end(), copy.begin(), copy.end());
  words.push_back(0x4a000038);
  auto report = aot::discover_vu0_programs(image(words));
  REQUIRE(report);
  REQUIRE(report->programs.size() == 1);
  CHECK(report->programs[0].call_path == std::vector<std::uint32_t>{0x1004});
  CHECK(report->calls[0].caller_pcs == std::vector<std::uint32_t>{0x1004});
  CHECK(std::find(report->control_xrefs.begin(), report->control_xrefs.end(),
                  aot::VuControlXref{0x1004, 0x1040, true, true}) !=
        report->control_xrefs.end());
}

TEST_CASE("VU call chains restore stack-saved return targets and distinguish "
          "later root calls") {
  auto words = copy_words();
  // First nested call uses already-uploaded microcode; then JR resumes the
  // root.
  words.insert(words.end(), {0x0c000414, 0, 0x4a000038, 0x0800040e, 0});
  words.resize(20, 0); // callee at0x1050
  words.insert(words.end(), {0x34055000, 0xfcbf0000, 0x0c00041c, 0, 0xdcbf0000,
                             0x03e00008, 0, 0});
  words.insert(words.end(), {0x4a000038, 0x03e00008, 0}); // inner at0x1070
  auto report = aot::discover_vu0_programs(image(words));
  REQUIRE(report);
  REQUIRE(report->calls.size() == 2);
  REQUIRE(report->programs.size() == 2);
  auto inner = std::find_if(report->programs.begin(), report->programs.end(),
                            [](const auto &p) { return p.call_pc == 0x1070; });
  auto root = std::find_if(report->programs.begin(), report->programs.end(),
                           [](const auto &p) { return p.call_pc == 0x1034; });
  REQUIRE(inner != report->programs.end());
  REQUIRE(root != report->programs.end());
  CHECK(inner->call_path == std::vector<std::uint32_t>{0x102c, 0x1058});
  CHECK(root->call_path.empty());
}

TEST_CASE("VU discovery rejects a nonempty canonical module without an entry") {
  auto module = upload();
  module.has_entry = false;
  module.entry_pc = 0;
  auto report = aot::discover_vu0_programs(module);
  REQUIRE_FALSE(report);
  CHECK(report.error().kind == ir::IrErrorKind::malformed);
}

TEST_CASE(
    "VU analysis respects aliases and rejects unknown or incomplete uploads") {
  auto aliases = aot::discover_vu0_programs(upload({0x4a000038}, 0xb100));
  REQUIRE(aliases);
  REQUIRE(aliases->programs.size() == 1);
  for (auto suffix :
       {std::vector<std::uint32_t>{
            0xac240000, 0x4a000038}, // r4 unknown overwrites first word
        std::vector<std::uint32_t>{0xac850000,
                                   0x4a000038},    // unknown destination
        std::vector<std::uint32_t>{0x4a0000b8}}) { // unuploaded entry=16
    auto report = aot::discover_vu0_programs(upload(suffix));
    REQUIRE(report);
    REQUIRE(report->calls.size() == 1);
    CHECK_FALSE(report->calls[0].resolved);
    CHECK(report->programs.empty());
    CHECK_FALSE(report->boundaries.empty());
  }
}

TEST_CASE("VU analysis forks conflicting paths and captures branch condition "
          "before its slot") {
  // Unknown r4 decides whether to replace the first lower word. Both versions
  // are valid snapshots; they remain guarded candidates, never a joined value.
  auto module =
      upload({0x10800003, 0x00000000, 0x34030000, 0xac230000, 0x4a000038});
  auto report = aot::discover_vu0_programs(module);
  REQUIRE(report);
  REQUIRE(report->programs.size() == 2);
  CHECK(report->programs[0].bytes != report->programs[1].bytes);
  auto captured = aot::discover_vu0_programs(
      upload({0x10200002, 0x24010000, 0x4a000038, 0x00000000}));
  REQUIRE(captured);
  REQUIRE(captured->programs.size() == 1); // r1 was nonzero before the slot.
}

TEST_CASE(
    "VU discovery forks ordinary and likely slots without sharing writes") {
  const auto original = upload().image.bytes;
  const std::vector<std::byte> micro(original.end() - 16, original.end());
  // Both edges reach the same start. An ordinary branch executes the store on
  // both paths, while an unresolved likely branch must retain both versions.
  for (const auto branch : {0x10800001U, 0x50800001U, 0x50200001U}) {
    auto report =
        aot::discover_vu0_programs(upload({branch, 0xac200000, 0x4a000038}));
    REQUIRE(report);
    REQUIRE(report->calls.size() == 1);
    CHECK(report->calls[0].resolved);
    if (branch == 0x50800001) {
      REQUIRE(report->programs.size() == 2);
      CHECK(report->programs[0].bytes == micro); // fallthrough first
      CHECK(report->programs[1].bytes != micro);
      CHECK(report->programs[1].upload_pcs.back() == 0x1030);
    } else {
      REQUIRE(report->programs.size() == 1);
      CHECK((report->programs[0].bytes == micro) == (branch == 0x50200001));
    }
  }
}

TEST_CASE("Unresolved conditional links preserve distinct call histories") {
  auto report = aot::discover_vu0_programs(
      upload({0x04910002, 0, 0x4a000038, 0x4a000038}));
  REQUIRE(report);
  REQUIRE(report->calls.size() == 2);
  REQUIRE(report->programs.size() == 3);
  CHECK(report->programs[0].call_pc == 0x1034);
  CHECK(report->programs[0].call_path.empty());
  CHECK(report->programs[1].call_pc == 0x1038);
  CHECK(report->programs[1].call_path.empty());
  CHECK(report->programs[2].call_pc == 0x1038);
  CHECK(report->programs[2].call_path == std::vector<std::uint32_t>{0x102c});
}

TEST_CASE(
    "VU blocks collected from a report own sorted distinct byte versions") {
  aot::VuDiscovery report;
  aot::VuProgramCandidate first, second;
  ps2::VuBlock a, b, c;
  a.micro_pc = b.micro_pc = 0;
  c.micro_pc = 16;
  a.bytes = {std::byte{1}};
  b.bytes = {std::byte{2}};
  c.bytes = {std::byte{0}};
  // Hash equality cannot discard a different content version at the same PC.
  a.crc32c = b.crc32c = 42;
  first.blocks = {c, b, a};
  second.blocks = {a, c, b};
  report.programs = {first, second};
  const auto collected = aot::collect_vu0_blocks(report);
  REQUIRE(collected.size() == 3);
  CHECK(collected[0].bytes == a.bytes);
  CHECK(collected[1].bytes == b.bytes);
  CHECK(collected[2].micro_pc == c.micro_pc);
  report.programs.clear();
  CHECK(collected[0].bytes == a.bytes);
  CHECK(collected[1].bytes == b.bytes);
  CHECK(collected[2].bytes == c.bytes);
  CHECK(aot::collect_vu0_blocks(report).empty());
}

TEST_CASE(
    "VU discovery inventories unreachable calls and reports resource limits") {
  auto skipped = aot::discover_vu0_programs(
      upload({0x0800040e, 0, 0x4a000038, 0x4a000038}));
  REQUIRE(skipped);
  REQUIRE(skipped->calls.size() == 2);
  CHECK_FALSE(skipped->calls[0].resolved);
  CHECK(skipped->calls[1].resolved);
  auto limited = aot::discover_vu0_programs(upload(), {4, 2});
  REQUIRE(limited);
  CHECK(limited->programs.empty());
  CHECK_FALSE(limited->boundaries.empty());
  CHECK_FALSE(aot::discover_vu0_programs(upload(), {0, 2}));
}

TEST_CASE(
    "VU discovery does not truncate invalid high bits of indirect targets") {
  // r2=0x0000000100001040: a low32-only lookup would wrongly enter the callee.
  std::vector<std::uint32_t> words{0x34020001, 0x0002103c, 0x34421040,
                                   0x00400008, 0};
  words.resize(16, 0);
  auto copy = copy_words();
  words.insert(words.end(), copy.begin(), copy.end());
  words.push_back(0x4a000038);
  auto report = aot::discover_vu0_programs(image(words));
  REQUIRE(report);
  REQUIRE(report->calls.size() == 1);
  CHECK(report->programs.empty());
  CHECK(report->control_xrefs.empty());
  CHECK(std::any_of(
      report->boundaries.begin(), report->boundaries.end(), [](const auto &b) {
        return b.guest_pc == 0x100c &&
               b.message.find("full-width control target") != std::string::npos;
      }));
}

TEST_CASE("VU discovery stops at unmodeled device reads before a later start") {
  auto report =
      aot::discover_vu0_programs(upload({0x3c051000, 0x8ca44000, 0x4a000038}));
  REQUIRE(report);
  REQUIRE(report->calls.size() == 1);
  CHECK(report->programs.empty());
  CHECK(std::any_of(report->boundaries.begin(), report->boundaries.end(),
                    [](const auto &b) {
                      return b.guest_pc == 0x1030 &&
                             b.message.find("device load") != std::string::npos;
                    }));
}

TEST_CASE("Fresh VU0 homebrew discovers the real copy loop without ELF symbol "
          "hints") {
  const auto *path = std::getenv("REEMOTION_TEST_VU0_ELF");
  REQUIRE(path);
  auto elf = aot::read_ps2_elf(path);
  REQUIRE(elf);
  auto module = ir::lift_elf(*elf);
  REQUIRE(module);
  auto report = aot::discover_vu0_programs(*module);
  REQUIRE(report);
  REQUIRE(report->calls.size() == 11);
  REQUIRE(report->programs.size() == 11);
  const auto smoke =
      std::find_if(report->programs.begin(), report->programs.end(),
                   [](const auto &p) { return p.bytes.size() == 96; });
  REQUIRE(smoke != report->programs.end());
  const auto &program = *smoke;
  CHECK(program.bytes.size() == 96);
  CHECK(program.micro_entry == 0);
  std::vector<std::byte> expected;
  const std::uint32_t words[]{
      0x01e10000, 0x2ff, 0x01e20001, 0x2ff,      0x8000033c, 0x2ff,
      0x8000033c, 0x2ff, 0x8000033c, 0x2ff,      0x8000033c, 0x01e208e8,
      0x8000033c, 0x2ff, 0x8000033c, 0x2ff,      0x8000033c, 0x2ff,
      0x03e01802, 0x2ff, 0x8000033c, 0x400002ff, 0x8000033c, 0x2ff};
  for (auto word : words)
    append(expected, word);
  CHECK(program.bytes == expected);
  REQUIRE(program.upload_pcs.size() == 1);
  const auto writer = std::find_if(
      module->instructions.begin(), module->instructions.end(),
      [&](const auto &i) { return i.guest_pc == program.upload_pcs[0]; });
  REQUIRE(writer != module->instructions.end());
  CHECK(writer->opcode == ps2::EeOpcode::SQ);
}

TEST_CASE("VU discovery retains high Guest32 keys and sorted unique xrefs") {
  // fffffffc must not collide with a 32-bit DenseMap sentinel.
  auto high = aot::discover_vu0_programs(image({0, 0x4a000038}, 0xfffffff8));
  REQUIRE(high);
  REQUIRE(high->calls.size() == 1);
  CHECK(high->calls[0].guest_pc == 0xfffffffc);
  CHECK(high->calls[0].predecessors == std::vector<std::uint32_t>{0xfffffff8});
  CHECK_FALSE(high->calls[0].resolved);

  // Every branch targets the same call; the final slot also falls through.
  // Deduplication must preserve PC order rather than hash iteration order.
  constexpr unsigned branches = 160;
  std::vector<std::uint32_t> words;
  std::vector<std::uint32_t> expected;
  for (unsigned i = 0; i < branches; ++i) {
    words.push_back(0x10000000U | (2 * (branches - i) - 1));
    words.push_back(0);
    expected.push_back(0x1004 + i * 8);
  }
  words.push_back(0x4a000038);
  auto report = aot::discover_vu0_programs(image(std::move(words)));
  REQUIRE(report);
  REQUIRE(report->calls.size() == 1);
  CHECK(report->calls[0].predecessors == expected);
}

TEST_CASE(
    "VU byte facts survive growth and unknown bytes shadow initialized data") {
  auto words = copy_words();
  // Force growth beyond initial byte capacity, without touching source/code.
  words.push_back(0x34045000); // r4 = RAM destination
  for (unsigned i = 0; i < 8192; i += 4)
    words.push_back(0xac800000 | i); // sw r0, i(r4)
  const auto call = 0x10000 + unsigned(words.size()) * 4;
  words.push_back(0x4a000038);
  auto report = aot::discover_vu0_programs(image(words, 0x10000));
  REQUIRE(report);
  REQUIRE(report->programs.size() == 1);
  CHECK(report->programs[0].call_pc == call);
  CHECK(report->programs[0].upload_pcs ==
        std::vector<std::uint32_t>{0x10010, 0x10018, 0x10020, 0x10028});
  // Unknown writes must shadow initialized bytes after rehashing as well.
  words.pop_back();
  words.insert(words.end(), {0xa04a0000, 0x8c430000, 0xac230000, 0x4a000038});
  auto unknown = aot::discover_vu0_programs(image(words, 0x10000));
  REQUIRE(unknown);
  CHECK(unknown->programs.empty());
  CHECK_FALSE(unknown->calls[0].resolved);
}

TEST_CASE(
    "VU discovery propagates checked constants and conditional likely links") {
  // A proved-false trap preserves the uploaded image and a proved-true trap
  // ends this path; no stale continuation can discover the later start.
  auto good = aot::discover_vu0_programs(
      upload({0x24040001, 0x60850001, 0x04ac0000, 0x4a000038}));
  REQUIRE(good);
  REQUIRE(good->calls.size() == 1);
  CHECK(good->calls[0].resolved);
  auto bad = aot::discover_vu0_programs(
      upload({0x24040001, 0x60850001, 0x04ac0002, 0x4a000038}));
  REQUIRE(bad);
  CHECK(bad->programs.empty());
  for (uint32_t branch : {0x04920002u, 0x04930002u}) {
    auto report =
        aot::discover_vu0_programs(upload({branch, 0, 0x4a000038, 0x4a000038}));
    REQUIRE(report);
    REQUIRE(report->calls.size() == 2);
    REQUIRE(report->programs.size() == 3);
    CHECK(report->programs[0].call_pc == 0x1034);
    CHECK(report->programs[0].call_path.empty());
    CHECK(report->programs[1].call_path.empty());
    CHECK(report->programs[2].call_path == std::vector<uint32_t>{0x102c});
  }
}
