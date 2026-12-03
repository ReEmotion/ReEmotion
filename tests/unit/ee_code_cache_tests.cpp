#include "mapping_test_view.hpp"
#include "reemotion/runtime/ee_code_cache.hpp"
#include "reemotion/runtime/ee_context.h"
#include "reemotion/support/crash.hpp"
#include "stub/ee_code_pages.h"
#include <array>
#include <cstring>
#include <doctest/doctest.h>
#include <fstream>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace reemotion::runtime;
class Backing {
  void *pointer_;
  std::size_t bytes_;

public:
  explicit Backing(std::size_t bytes)
      : pointer_(::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)),
        bytes_(bytes) {}
  ~Backing() {
    if (pointer_ != MAP_FAILED)
      ::munmap(pointer_, bytes_);
  }
  Backing(const Backing &) = delete;
  Backing &operator=(const Backing &) = delete;
  std::uint8_t *data() const {
    return pointer_ == MAP_FAILED ? nullptr
                                  : static_cast<std::uint8_t *>(pointer_);
  }
};
std::uint32_t candidate_entry(ReEmotionMachineV1 *, ReEmotionEeContextV1 *) {
  return 0;
}
std::uint32_t relative_candidate_entry(ReEmotionMachineV1 *,
                                       ReEmotionEeContextV1 *,
                                       const ReEmotionEeBindingV1 *) {
  return 0;
}
} // namespace

TEST_CASE("EE code-page faults coexist with fatal crash diagnostics") {
  char path[] = "/tmp/reemotion-code-crash-XXXXXX";
  const auto fd = ::mkstemp(path);
  REQUIRE(fd >= 0);
  ::close(fd);
  ::unlink(path);
  struct Remove {
    const char *path;
    ~Remove() { ::unlink(path); }
  } remove{path};
  auto diagnostics = reemotion::support::CrashDiagnostics::create(path);
  REQUIRE(diagnostics);
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 4> source{};
  const EeCodeBlock block{
      1,      0x1000,         0, CodeFingerprint::crc32c, guest_crc32c(source),
      source, candidate_entry};
  auto cache = EeCodeCache::create(memory, {&block, 1});
  REQUIRE(cache);
  CHECK((*cache)->find(block.pc) == &block);
  ram.data()[0x1000] = 1; // Expected protection fault must return normally.
  CHECK_FALSE((*cache)->find(block.pc));
  auto report = [&] {
    std::ifstream input(path);
    return std::string(std::istreambuf_iterator<char>(input), {});
  };
  CHECK(report().find("REEMOTION CRASH v1") == std::string::npos);
  const auto child = ::fork();
  REQUIRE(child >= 0);
  if (!child) {
    const rlimit no_core{0, 0};
    ::setrlimit(RLIMIT_CORE, &no_core);
    ::alarm(10);
    ::raise(SIGSEGV); // Unrelated fault must chain through the installed guard.
    ::_exit(77);
  }
  int status{};
  REQUIRE(::waitpid(child, &status, 0) == child);
  REQUIRE(WIFSIGNALED(status));
  CHECK(WTERMSIG(status) == SIGSEGV);
  CHECK(report().find("REEMOTION CRASH v1") != std::string::npos);
  CHECK(report().ends_with("END REEMOTION CRASH\n"));
}

TEST_CASE("EE fixed and relative lookup preserve precedence and revalidation") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array first{std::byte{1}, std::byte{2}, std::byte{3},
                         std::byte{4}, std::byte{5}, std::byte{6},
                         std::byte{7}, std::byte{8}};
  auto second = first;
  second[7] = std::byte{9};
  // Intentionally unsorted. Equal relative keys retain package order; a
  // matching fixed entry wins even though relative entries sort before it.
  const std::array blocks{
      EeCodeBlock{1, 0x8000, 0, CodeFingerprint::crc32c, guest_crc32c(first),
                  first, candidate_entry},
      EeCodeBlock{2, 0, 0, CodeFingerprint::crc32c, guest_crc32c(first), first,
                  nullptr, true, relative_candidate_entry},
      EeCodeBlock{3, 0, 0, CodeFingerprint::crc32c, guest_crc32c(first), first,
                  nullptr, true, relative_candidate_entry},
      EeCodeBlock{4, 4, 0, CodeFingerprint::crc32c, guest_crc32c(first), first,
                  nullptr, true, relative_candidate_entry},
      EeCodeBlock{5, 0, 0, CodeFingerprint::crc32c, guest_crc32c(second),
                  second, nullptr, true, relative_candidate_entry}};
  for (const auto base : {0x8000U, 0x9000U, 0xa000U})
    std::memcpy(ram.data() + base, first.data(), first.size());
  auto cache = EeCodeCache::create(memory, blocks);
  REQUIRE(cache);
  CHECK((*cache)->find(0x8000) == &blocks[0]);
  CHECK((*cache)->find(0x9000) == &blocks[1]);
  CHECK((*cache)->find(0xa004) == &blocks[3]);
  CHECK_FALSE((*cache)->find(0x9000, 1));
  CHECK_FALSE((*cache)->find(0xb000));
  std::memcpy(ram.data() + 0x8000, second.data(), second.size());
  CHECK((*cache)->find(0x8000) == &blocks[4]);
  ram.data()[0x9007] = 9;
  CHECK((*cache)->find(0x9000) == &blocks[4]);
  ram.data()[0x9007] = 10;
  CHECK_FALSE((*cache)->find(0x9000));
  ram.data()[0x9007] = 8;
  CHECK((*cache)->find(0x9000) == &blocks[1]);
  CHECK((*cache)->find(0x8000) == &blocks[4]);
}

TEST_CASE(
    "EE GxHash128 code selection distinguishes colliding package CRC32C") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 8> first{};
  // Independently solved CRC32C suffix, not a digest supplied by the cache.
  const std::array second{std::byte{1},    std::byte{0},    std::byte{0},
                          std::byte{0},    std::byte{0xb8}, std::byte{0xaa},
                          std::byte{0x45}, std::byte{0xdd}};
  CHECK(guest_crc32c(first) == 0x8c28b28a);
  CHECK(guest_crc32c(second) == 0x8c28b28a);
  const std::array blocks{EeCodeBlock{1, 0x1000, 0, CodeFingerprint::crc32c,
                                      0x8c28b28a, first, candidate_entry},
                          EeCodeBlock{2, 0x1000, 0, CodeFingerprint::crc32c,
                                      0x8c28b28a, second, candidate_entry}};
  {
    auto cache = EeCodeCache::create(memory, blocks);
    REQUIRE_MESSAGE(cache, (cache ? "" : cache.error().message));
    CHECK((*cache)->find(0x1000) == &blocks[0]);
    CHECK((*cache)->state().epoch == 0);
    CHECK_FALSE((*cache)->find(0x1000, 1));
    CHECK_FALSE(EeCodeCache::create(memory, blocks));

    // The first write faults once; the handler only makes the page writable
    // and marks it dirty. Ordinary selection performs all source validation.
    std::memcpy(ram.data() + 0x1000, second.data(), second.size());
    CHECK((*cache)->find(0x1000) == &blocks[1]);
    CHECK((*cache)->state().manual == 1);
    CHECK((*cache)->state().epoch == 1);
    CHECK_FALSE((*cache)->valid(1, 0x1000));
    CHECK((*cache)->valid(2, 0x1000));

    // Pages that have been written stay under manual checks. Another change
    // must invalidate the candidate even without another protection fault.
    ram.data()[0x1001] = 7;
    CHECK_FALSE((*cache)->find(0x1000));
    std::memcpy(ram.data() + 0x1000, first.data(), first.size());
    CHECK((*cache)->find(0x1000) == &blocks[0]);
  }
  // Destruction releases protection and the owner binding for another run.
  ram.data()[0x1000] = 3;
  auto again = EeCodeCache::create(memory, blocks);
  REQUIRE(again);
  CHECK_FALSE((*again)->find(0x1000));
}

TEST_CASE("EE kernel-write preparation changes only checked backing pages") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 4> source{};
  const EeCodeBlock block{
      1,      0x70000000,     0, CodeFingerprint::crc32c, guest_crc32c(source),
      source, candidate_entry};
  auto cache = EeCodeCache::create(memory, {&block, 1});
  REQUIRE(cache);
  CHECK((*cache)->find(block.pc) == &block);
  REQUIRE((*cache)->prepare_write(2, 0, 4));
  CHECK((*cache)->state().epoch == 1);
  spr.data()[0] = 1;
  CHECK_FALSE((*cache)->find(block.pc));
  CHECK_FALSE((*cache)->prepare_write(0, 0, 4));
  CHECK_FALSE((*cache)->prepare_write(2, REEMOTION_STUB_SPR_BYTES, 1));
  CHECK((*cache)->state().epoch == 1);
  REQUIRE((*cache)->prepare_write(2, REEMOTION_STUB_SPR_BYTES, 0));
}

TEST_CASE("EE code selection uses admitted length and cached GxHash128 only") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  std::array<std::byte, 8> expected{};
  EeCodeBlock block{1,
                    0x1000,
                    0,
                    CodeFingerprint::crc32c,
                    guest_crc32c(expected),
                    expected,
                    candidate_entry};
  auto cache = EeCodeCache::create(memory, {&block, 1});
  REQUIRE(cache);
  CHECK((*cache)->find(block.pc) == &block);
  // Mutate the test-only expected backing after admission. Production package
  // sources are sealed; this proves selection no longer rereads/compares them.
  expected[0] = std::byte{1};
  CHECK((*cache)->find(block.pc) == &block);
  CHECK((*cache)->valid(block.image, block.pc));
  block.source = std::span(expected).first(4);
  CHECK_FALSE((*cache)->find(block.pc));
  block.source = expected;
  CHECK((*cache)->find(block.pc) == &block);
  ram.data()[0x1000] = 1;
  CHECK_FALSE((*cache)->find(block.pc));
  CHECK_FALSE((*cache)->valid(block.image, block.pc));
  ram.data()[0x1000] = 0;
  CHECK((*cache)->find(block.pc) == &block);
}

TEST_CASE(
    "Complete EE instruction coverage rearms only a bounded unchanged image") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 4> source{};
  const EeCodeBlock block{
      1,      0x1000,         0, CodeFingerprint::crc32c, guest_crc32c(source),
      source, candidate_entry};
  const std::array ranges{ReEmotionProtectedRangeV0{1, 0x1000, 0x1004},
                          ReEmotionProtectedRangeV0{1, 0x3000, 0x3004}};
  const std::vector<reemotion::support::MemoryHash128> hashes(
      ranges.size(), reemotion::support::memory_hash(source));
  auto cache = EeCodeCache::create(memory, {&block, 1}, {1, ranges, hashes});
  REQUIRE(cache);
  ReEmotionMachineV1 machine{};
  machine.memory = &memory;
  machine.code = &(*cache)->state();
  ReEmotionEeContextV1 cpu{};
  cpu.pc = block.pc;
  for (unsigned i = 0; i < 8; ++i) {
    // Data sharing the first code page changes; no instruction has changed.
    ram.data()[0x1100] = i + 1;
    REQUIRE((*cache)->execute(block, machine, cpu) == 0);
    CHECK((*cache)->state().manual == (i < 4 ? 0 : 1));
  }
  CHECK((*cache)->state().epoch == 5);
  // An instruction page with no native entry is protected as well.
  ram.data()[0x3000] = 1;
  CHECK((*cache)->find(block.pc) == &block);
  CHECK((*cache)->state().epoch == 6);
  CHECK((*cache)->state().manual == 1);
}

TEST_CASE("EE rearming rejects changed instructions outside the admitted entry "
          "prefix") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 4> source{};
  const EeCodeBlock block{
      1,      0x1000,         0, CodeFingerprint::crc32c, guest_crc32c(source),
      source, candidate_entry};
  const std::array ranges{ReEmotionProtectedRangeV0{1, 0x1000, 0x1004},
                          ReEmotionProtectedRangeV0{1, 0x3000, 0x3004}};
  const std::vector<reemotion::support::MemoryHash128> hashes(
      ranges.size(), reemotion::support::memory_hash(source));
  auto cache = EeCodeCache::create(memory, {&block, 1}, {1, ranges, hashes});
  REQUIRE(cache);
  ReEmotionMachineV1 machine{};
  machine.memory = &memory;
  ReEmotionEeContextV1 cpu{};
  cpu.pc = block.pc;
  ram.data()[0x3000] = 1;
  CHECK((*cache)->find(block.pc) == &block); // Prefix remains a match.
  REQUIRE((*cache)->execute(block, machine, cpu) == 0);
  CHECK((*cache)->state().manual == 1); // Full instruction proof refused.
  ram.data()[0x1000] = 1;
  CHECK_FALSE((*cache)->find(block.pc));
}

TEST_CASE(
    "EE page proof isolates shared-data writes and tracks later code writes") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 4> source{};
  const std::array blocks{
      EeCodeBlock{1, 0x1000, 0, CodeFingerprint::crc32c, guest_crc32c(source),
                  source, candidate_entry},
      EeCodeBlock{1, 0x3000, 0, CodeFingerprint::crc32c, guest_crc32c(source),
                  source, candidate_entry}};
  const std::array ranges{ReEmotionProtectedRangeV0{1, 0x1000, 0x1004},
                          ReEmotionProtectedRangeV0{1, 0x3000, 0x3004}};
  const std::array hashes{reemotion::support::memory_hash(source),
                          reemotion::support::memory_hash(source)};
  auto cache = EeCodeCache::create(memory, blocks, {1, ranges, hashes});
  REQUIRE(cache);
  auto &state = (*cache)->state();
  REQUIRE(state.reserved == REEMOTION_EE_CODE_PAGES_V1);
  const auto &proof = *reinterpret_cast<const ReEmotionEeCodePagesV1 *>(
      const_cast<const int32_t *>(state.dirty));
  ReEmotionMachineV1 machine{};
  machine.memory = &memory;
  machine.code = &state;
  ReEmotionEeContextV1 cpu{};
  cpu.pc = blocks[0].pc;
  for (unsigned i = 0; i < 8; ++i) {
    ram.data()[0x1100] = i + 1;
    REQUIRE((*cache)->execute(blocks[0], machine, cpu) == 0);
  }
  CHECK(state.manual == 1);
  CHECK(proof.pages[0][0x1000 >> proof.page_shift] == 2);
  CHECK(proof.pages[0][0x3000 >> proof.page_shift] == 1);
  // A new write to the still protected page must invalidate that page too.
  ram.data()[0x3000] = 1;
  CHECK_FALSE((*cache)->find(blocks[1].pc));
  CHECK(proof.pages[0][0x3000 >> proof.page_shift] == 2);
  CHECK(state.epoch == 6);
  ram.data()[0x3000] = 2; // Writable already; no new fault or epoch.
  CHECK_FALSE((*cache)->find(blocks[1].pc));
  CHECK(state.epoch == 6);
  ram.data()[0x3000] = 0;
  CHECK((*cache)->find(blocks[1].pc) == &blocks[1]);
}

TEST_CASE(
    "EE page proof requires unchanged initial complete instruction bytes") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 4> source{};
  const EeCodeBlock block{
      1,      0x1000,         0, CodeFingerprint::crc32c, guest_crc32c(source),
      source, candidate_entry};
  const std::array ranges{ReEmotionProtectedRangeV0{1, 0x1000, 0x1004},
                          ReEmotionProtectedRangeV0{1, 0x3000, 0x3004}};
  const std::array hashes{reemotion::support::memory_hash(source),
                          reemotion::support::memory_hash(source)};
  ram.data()[0x3000] = 1; // No entry prefix covers this changed dependency.
  auto cache = EeCodeCache::create(memory, {&block, 1}, {1, ranges, hashes});
  REQUIRE(cache);
  CHECK((*cache)->state().manual == 1);
  CHECK((*cache)->state().reserved == 0);
  CHECK((*cache)->find(block.pc) == &block);
}

TEST_CASE("EE page proof declines overlapping RAM and scratchpad backings") {
  Backing ram(REEMOTION_STUB_RAM_BYTES);
  REQUIRE(ram.data());
  // Both banks are addressable, but protection faults hit RAM's page record
  // first. A protected SPR record cannot certify bytes changed via that alias.
  TestMemoryView memory(ram.data(), ram.data() + 0x1000);
  const std::array<std::byte, 4> source{};
  const EeCodeBlock block{
      1,      0x70000000,     0, CodeFingerprint::crc32c, guest_crc32c(source),
      source, candidate_entry};
  const std::array ranges{ReEmotionProtectedRangeV0{1, 0x1000, 0x1004},
                          ReEmotionProtectedRangeV0{2, 0, 4}};
  const std::array hashes{reemotion::support::memory_hash(source),
                          reemotion::support::memory_hash(source)};
  auto cache = EeCodeCache::create(memory, {&block, 1}, {1, ranges, hashes});
  REQUIRE(cache);
  CHECK((*cache)->state().reserved == 0);
  ram.data()[0x1000] = 1;
  CHECK_FALSE((*cache)->find(block.pc));
  CHECK((*cache)->state().manual == 1);
}

namespace {
struct NestedRearm {
  EeCodeCache *cache;
  const EeCodeBlock *child;
  ReEmotionMappingStateV1 *original;
  bool stayed_manual{};
};
thread_local NestedRearm *nested_rearm{};
std::uint32_t other_binding_entry(ReEmotionMachineV1 *machine,
                                  ReEmotionEeContextV1 *cpu) {
  auto &probe = *nested_rearm;
  auto *saved = machine->memory->mapping;
  const auto pc = cpu->pc;
  machine->memory->mapping = probe.original;
  cpu->pc = probe.child->pc;
  const auto result = probe.cache->execute(*probe.child, *machine, *cpu);
  probe.stayed_manual = probe.cache->state().manual == 1;
  machine->memory->mapping = saved;
  cpu->pc = pc;
  return result;
}
} // namespace
TEST_CASE("EE rearming preserves checks while an unverified binding retains a "
          "native frame") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 4> source{};
  const std::array blocks{
      EeCodeBlock{1, 0x1000, 0, CodeFingerprint::crc32c, guest_crc32c(source),
                  source, candidate_entry},
      EeCodeBlock{1, 0x2000, 0, CodeFingerprint::crc32c, guest_crc32c(source),
                  source, other_binding_entry}};
  const std::array ranges{ReEmotionProtectedRangeV0{1, 0x1000, 0x1004},
                          ReEmotionProtectedRangeV0{1, 0x2000, 0x2004}};
  const std::vector<reemotion::support::MemoryHash128> hashes(
      ranges.size(), reemotion::support::memory_hash(source));
  auto cache = EeCodeCache::create(memory, blocks, {1, ranges, hashes});
  REQUIRE(cache);
  ReEmotionMachineV1 machine{};
  machine.memory = &memory;
  ReEmotionEeContextV1 cpu{};
  cpu.pc = 0x2000;
  auto *original = memory.mapping;
  auto replacement = *original;
  ++replacement.identity;
  NestedRearm probe{cache->get(), &blocks[0], original};
  nested_rearm = &probe;
  memory.mapping = &replacement;
  const auto result = (*cache)->execute(blocks[1], machine, cpu);
  nested_rearm = nullptr;
  memory.mapping = original;
  REQUIRE(result == 0);
  CHECK(probe.stayed_manual);
  CHECK((*cache)->state().manual == 1);
  cpu.pc = blocks[0].pc;
  REQUIRE((*cache)->execute(blocks[0], machine, cpu) == 0);
  CHECK((*cache)->state().manual == 0);
}

TEST_CASE("EE complete coverage refuses malformed ranges and changed mapping "
          "bindings") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 4> source{};
  const EeCodeBlock block{
      1,      0x1000,         0, CodeFingerprint::crc32c, guest_crc32c(source),
      source, candidate_entry};
  const std::array invalid{ReEmotionProtectedRangeV0{3, 0, 4}};
  const std::array invalid_hash{reemotion::support::memory_hash(source)};
  CHECK_FALSE(
      EeCodeCache::create(memory, {&block, 1}, {1, invalid, invalid_hash}));
  const std::array ranges{ReEmotionProtectedRangeV0{1, 0x1000, 0x1004}};
  const std::vector<reemotion::support::MemoryHash128> hashes(
      ranges.size(), reemotion::support::memory_hash(source));
  auto cache = EeCodeCache::create(memory, {&block, 1}, {1, ranges, hashes});
  REQUIRE(cache);
  ReEmotionMachineV1 machine{};
  machine.memory = &memory;
  ReEmotionEeContextV1 cpu{};
  cpu.pc = block.pc;
  ram.data()[0x1100] = 1;
  REQUIRE((*cache)->execute(block, machine, cpu) == 0);
  CHECK((*cache)->state().manual == 0);
  ++memory.mapping->identity;
  REQUIRE((*cache)->execute(block, machine, cpu) == 0);
  CHECK((*cache)->state().manual == 1);
  auto *original = memory.mapping;
  auto replacement = *original;
  memory.mapping = &replacement;
  const auto status = (*cache)->execute(block, machine, cpu);
  memory.mapping = original;
  CHECK(status == 0);
  CHECK((*cache)->state().manual == 1);
}

TEST_CASE("EE coverage identity remains the original installation snapshot") {
  Backing ram(REEMOTION_STUB_RAM_BYTES), spr(REEMOTION_STUB_SPR_BYTES);
  REQUIRE(ram.data());
  REQUIRE(spr.data());
  TestMemoryView memory(ram.data(), spr.data());
  const std::array<std::byte, 4> source{};
  const EeCodeBlock block{
      1,      0x1000,         0, CodeFingerprint::crc32c, guest_crc32c(source),
      source, candidate_entry};
  const std::array ranges{ReEmotionProtectedRangeV0{1, 0x1000, 0x1004},
                          ReEmotionProtectedRangeV0{1, 0x3000, 0x3004}};
  std::vector<reemotion::support::MemoryHash128> hashes(
      ranges.size(), reemotion::support::memory_hash(source));
  ram.data()[0x3000] = 1; // A host initialization write after the snapshot.
  auto cache = EeCodeCache::create(memory, {&block, 1}, {1, ranges, hashes});
  REQUIRE(cache);
  CHECK((*cache)->state().manual == 1);
  ReEmotionMachineV1 machine{};
  machine.memory = &memory;
  ReEmotionEeContextV1 cpu{};
  cpu.pc = block.pc;
  REQUIRE((*cache)->execute(block, machine, cpu) == 0);
  CHECK((*cache)->state().manual == 1);
  hashes[1] = reemotion::support::memory_hash(
      std::as_bytes(std::span(ram.data() + 0x3000, 4)));
  ram.data()[0x1100] = 1;
  REQUIRE((*cache)->execute(block, machine, cpu) == 0);
  CHECK((*cache)->state().manual == 1); // Caller cannot change admitted hashes.
  ram.data()[0x3000] = 0;
  REQUIRE((*cache)->execute(block, machine, cpu) == 0);
  CHECK((*cache)->state().manual == 0);
}
