#include "reemotion/runtime/ee_code_cache.hpp"
#include "../aot/stub/ee_code_pages.h"
#include "../aot/stub/static_mapping.h"
#include "reemotion/runtime/ee_context.h"
#include "reemotion/runtime/memory_abi.h"
#include "reemotion/support/binary_profiling.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/memory_hash.hpp"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <mutex>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace reemotion::runtime {
namespace {
// Handler installation is process-wide; page state is confined to each
// execution thread. The handler never enters the allocator or the logger.
struct FaultPages {
  std::uint8_t *base[2]{};
  std::size_t size[2]{};
  std::size_t page{};
  volatile std::sig_atomic_t *pages[2]{};
  ReEmotionEeCodePagesV1 proof{};
};
thread_local FaultPages *active_pages = nullptr;
std::mutex handler_mutex;
std::uint32_t handler_users = 0;
struct sigaction previous_handler{};
void fault_handler(int signal, siginfo_t *info, void *context) {
  auto *state = active_pages;
  const auto address = reinterpret_cast<std::uintptr_t>(info->si_addr);
  if (state && info->si_code == SEGV_ACCERR) {
    for (unsigned bank = 0; bank < 2; ++bank) {
      const auto base = reinterpret_cast<std::uintptr_t>(state->base[bank]);
      if (address < base || address - base >= state->size[bank])
        continue;
      const auto index = (address - base) / state->page;
      if (state->pages[bank][index] == 1 &&
          ::syscall(SYS_mprotect, state->base[bank] + index * state->page,
                    state->page, PROT_READ | PROT_WRITE) == 0) {
        state->pages[bank][index] = 2;
        state->proof.dirty = 1;
        return;
      }
    }
  }
  if (previous_handler.sa_handler == SIG_IGN)
    return;
  if (previous_handler.sa_handler != SIG_DFL && previous_handler.sa_handler) {
    if (previous_handler.sa_flags & SA_SIGINFO)
      previous_handler.sa_sigaction(signal, info, context);
    else
      previous_handler.sa_handler(signal);
    return;
  }
  // Restore the prior disposition and let the faulting instruction fault
  // again. Do not convert unrelated host faults into guest dispatches.
  ::sigaction(signal, &previous_handler, nullptr);
}
Error io_error(const char *message) {
  return {std::error_code(errno, std::generic_category()), message};
}
} // namespace

struct EeCodeCache::Impl {
  ReEmotionMemoryViewV1 &memory;
  std::span<const EeCodeBlock> blocks;
  FaultPages faults;
  std::unique_ptr<std::sig_atomic_t[]> ram_pages, spr_pages;
  ReEmotionEeCodeStateV1 state{};
  // Keep package order for equal keys, but avoid scanning the whole catalogue
  // at every interpreter recovery boundary. This index owns no guest state.
  struct Candidate {
    const EeCodeBlock *block;
    std::uint32_t byte_count;
    support::MemoryHash128 hash;
  };
  std::vector<Candidate> entries;
  bool has_relative{};
  struct Proof {
    ReEmotionProtectedRangeV0 range;
    support::MemoryHash128 hash;
  };
  std::vector<Proof> coverage;
  const ReEmotionMappingStateV1 *coverage_mapping{};
  std::uint64_t coverage_identity{};
  bool certified() const {
    return memory.mapping == coverage_mapping && memory.mapping &&
           memory.mapping->identity == coverage_identity &&
           memory.mapping->stage_count == 1 && !memory.mapping->stage &&
           memory.ram == faults.base[0] && memory.scratchpad == faults.base[1];
  }
  unsigned rearm_budget = 4, unverified_active{};
  std::uint64_t rearm_epoch = UINT64_MAX;
#if REEMOTION_ENABLE_PROFILING
  unsigned rearmed{}, rejected{};
#endif
  void rearm() {
    if (coverage.empty() || !state.manual || !rearm_budget ||
        unverified_active || !certified() || rearm_epoch == state.epoch)
      return;
    --rearm_budget;
    rearm_epoch = state.epoch;
    for (const auto &proof : coverage) {
      const auto &r = proof.range;
      const auto *data = faults.base[r.bank - 1] + r.begin;
      if (support::memory_hash(
              std::as_bytes(std::span(data, r.end - r.begin))) != proof.hash) {
#if REEMOTION_ENABLE_PROFILING
        ++rejected;
#endif
        return;
      }
    }
    // Only reset manual checking after every written instruction page is
    // protected again. A partial mprotect failure retains manual checking.
    for (unsigned bank = 0; bank < 2; ++bank)
      for (std::size_t p = 0; p < faults.size[bank] / faults.page; ++p)
        if (faults.pages[bank][p] == 2) {
          if (::mprotect(faults.base[bank] + p * faults.page, faults.page,
                         PROT_READ) != 0)
            return;
          faults.pages[bank][p] = 1;
        }
    state.manual = 0;
#if REEMOTION_ENABLE_PROFILING
    ++rearmed;
#endif
  }
  bool installed{};
  explicit Impl(ReEmotionMemoryViewV1 &m, std::span<const EeCodeBlock> b)
      : memory(m), blocks(b) {}
  void observe() {
    if (faults.proof.dirty) {
      faults.proof.dirty = 0;
      ++state.epoch;
      state.manual = 1;
    }
  }
  const std::byte *source(const EeCodeBlock &b, std::uint32_t &bank,
                          std::uint32_t &offset, std::uint32_t base = 0) const {
    const auto *mapping = memory.mapping;
    if (!mapping || !mapping->stages || b.stage >= mapping->stage_count)
      return nullptr;
    const auto &stage = mapping->stages[b.stage];
    bank = reemotion_map_address(stage.ranges, stage.count,
                                 b.relative ? base : b.pc, b.source.size(), 1,
                                 &offset);
    if (bank != 1 && bank != 2)
      return nullptr;
    return reinterpret_cast<const std::byte *>(bank == 1 ? memory.ram
                                                         : memory.scratchpad) +
           offset;
  }
  bool matches(const Candidate &candidate, std::uint32_t pc = 0) {
    const auto &b = *candidate.block;
    if (b.source.size() != candidate.byte_count || !memory.mapping ||
        memory.mapping->stage != b.stage)
      return false;
    std::uint32_t bank{}, offset{};
    if (b.relative &&
        (pc < b.pc ||
         std::uint64_t(pc - b.pc) + candidate.byte_count > (1ULL << 32)))
      return false;
    const auto *p = source(b, bank, offset, b.relative ? pc - b.pc : 0);
    if (!p || b.algorithm != CodeFingerprint::crc32c)
      return false;
    const auto bytes = std::span(p, candidate.byte_count);
    return support::memory_hash(bytes) == candidate.hash;
  }
  bool protect(const EeCodeBlock &b, std::uint32_t base = 0) {
    std::uint32_t bank{}, offset{};
    if (!source(b, bank, offset, base))
      return false;
    for (auto p = offset / faults.page;
         p <= (offset + b.source.size() - 1) / faults.page; ++p) {
      auto &flag = faults.pages[bank - 1][p];
      // Ordinary admission leaves written pages under manual checks. Only
      // the complete, bounded rearm proof may restore their protection.
      if (flag == 0) {
        if (::mprotect(faults.base[bank - 1] + p * faults.page, faults.page,
                       PROT_READ) != 0)
          return false;
        flag = 1;
      }
    }
    return true;
  }
};
EeCodeCache::EeCodeCache(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
EeCodeCache::~EeCodeCache() {
  if (!impl_->installed)
    return;
#if REEMOTION_ENABLE_PROFILING
  const profiling::BinaryRecord record{.type =
                                           profiling::RecordType::diagnostic,
                                       .kind = 3,
                                       .identity = impl_->coverage.size(),
                                       .value0 = impl_->rearmed,
                                       .value1 = impl_->rejected};
  profiling::publish_binary({&record, 1});
#endif
  for (unsigned i = 0; i < 2; ++i)
    ::mprotect(impl_->faults.base[i], impl_->faults.size[i],
               PROT_READ | PROT_WRITE);
  active_pages = nullptr;
  std::lock_guard lock(handler_mutex);
  if (--handler_users == 0)
    ::sigaction(SIGSEGV, &previous_handler, nullptr);
}
Result<std::unique_ptr<EeCodeCache>>
EeCodeCache::create(ReEmotionMemoryViewV1 &memory,
                    std::span<const EeCodeBlock> blocks, EeCodeCoverage proof) {
  if (support::memory_hash_backend() != support::MemoryHashBackend::gxhash128)
    return failure(Error{{}, "EE code tracking requires host AES support"});
  if (active_pages || !memory.ram || !memory.scratchpad || !memory.mapping)
    return failure(
        Error{{}, "EE code tracking needs one owner and both backings"});
  auto impl = std::make_unique<Impl>(memory, blocks);
  const auto page = ::sysconf(_SC_PAGESIZE);
  if (page <= 0 || (page & (page - 1)) || REEMOTION_STUB_RAM_BYTES % page ||
      REEMOTION_STUB_SPR_BYTES % page ||
      reinterpret_cast<std::uintptr_t>(memory.ram) % page ||
      reinterpret_cast<std::uintptr_t>(memory.scratchpad) % page)
    return failure(
        Error{{}, "EE code tracking requires page-aligned backings"});
  impl->faults.page = page;
  impl->faults.base[0] = memory.ram;
  impl->faults.base[1] = memory.scratchpad;
  impl->faults.size[0] = REEMOTION_STUB_RAM_BYTES;
  impl->faults.size[1] = REEMOTION_STUB_SPR_BYTES;
  impl->ram_pages =
      std::make_unique<std::sig_atomic_t[]>(REEMOTION_STUB_RAM_BYTES / page);
  impl->spr_pages =
      std::make_unique<std::sig_atomic_t[]>(REEMOTION_STUB_SPR_BYTES / page);
  impl->faults.pages[0] = impl->ram_pages.get();
  impl->faults.pages[1] = impl->spr_pages.get();
  for (const auto &block : blocks)
    if (!block.image ||
        (block.relative ? (!block.relative_entry || block.entry)
                        : (!block.entry || block.relative_entry)) ||
        block.source.empty() || (block.pc & 3) || (block.source.size() & 3) ||
        block.source.size() > REEMOTION_STUB_RAM_BYTES ||
        (block.relative && block.pc >= block.source.size()) ||
        block.stage >= memory.mapping->stage_count ||
        block.algorithm != CodeFingerprint::crc32c ||
        code_fingerprint(block.algorithm, block.source) != block.fingerprint)
      return failure(Error{{}, "Invalid EE native candidate"});
  impl->entries.reserve(blocks.size());
  for (const auto &block : blocks)
    impl->entries.push_back({&block,
                             static_cast<std::uint32_t>(block.source.size()),
                             support::memory_hash(block.source)});
  impl->has_relative = std::any_of(blocks.begin(), blocks.end(),
                                   [](const auto &b) { return b.relative; });
  std::stable_sort(impl->entries.begin(), impl->entries.end(),
                   [](const auto &a, const auto &b) {
                     return std::pair(a.block->pc, a.block->stage) <
                            std::pair(b.block->pc, b.block->stage);
                   });
  if (proof.image && !proof.ranges.empty() && !memory.mapping->stage &&
      memory.mapping->stage_count == 1 &&
      std::all_of(blocks.begin(), blocks.end(), [&](const auto &b) {
        return !b.relative && b.image == proof.image;
      })) {
    if (proof.hashes.size() != proof.ranges.size())
      return failure(Error{{}, "Missing complete EE instruction hashes"});
    impl->coverage_mapping = memory.mapping;
    impl->coverage_identity = memory.mapping->identity;
    for (std::size_t index = 0; index < proof.ranges.size(); ++index) {
      const auto &r = proof.ranges[index];
      if (r.bank < 1 || r.bank > 2 || r.begin >= r.end ||
          ((r.begin | r.end) & 3) || r.end > impl->faults.size[r.bank - 1])
        return failure(Error{{}, "Invalid complete EE instruction coverage"});
      const auto *data = impl->faults.base[r.bank - 1] + r.begin;
      impl->coverage.push_back({r, proof.hashes[index]});
      if (support::memory_hash(std::as_bytes(
              std::span(data, r.end - r.begin))) != proof.hashes[index])
        impl->state.manual = 1;
    }
    // Coverage is useful only if it includes every stage-zero entry source.
    // Unknown/alternate images keep the original manual-check policy.
    for (const auto &candidate : impl->entries) {
      const auto &b = *candidate.block;
      if (b.stage)
        continue;
      std::uint32_t bank{}, offset{};
      if (!impl->source(b, bank, offset) || !impl->matches(candidate) ||
          !std::any_of(
              proof.ranges.begin(), proof.ranges.end(), [&](const auto &r) {
                return r.bank == bank && r.begin <= offset && r.end >= offset &&
                       candidate.byte_count <= r.end - offset;
              })) {
        impl->coverage.clear();
        break;
      }
    }
  }
  {
    std::lock_guard lock(handler_mutex);
    if (handler_users == 0) {
      struct sigaction handler{};
      handler.sa_sigaction = fault_handler;
      handler.sa_flags = SA_SIGINFO | SA_ONSTACK;
      ::sigemptyset(&handler.sa_mask);
      if (::sigaction(SIGSEGV, &handler, &previous_handler) != 0)
        return failure(io_error("Cannot install EE code-write handler"));
    }
    ++handler_users;
  }
  impl->state.owner = impl.get();
  impl->state.validate = [](void *owner, std::uint32_t image,
                            std::uint32_t pc) -> std::uint32_t {
    auto &self = *static_cast<Impl *>(owner);
    self.observe();
    for (const auto &candidate : self.entries) {
      const auto &b = *candidate.block;
      if (b.image == image && b.stage == self.memory.mapping->stage &&
          pc >= b.pc &&
          (b.relative ? self.matches(candidate, pc)
                      : pc - b.pc < b.source.size() && self.matches(candidate)))
        return 0;
    }
    return 1;
  };
  impl->state.dirty = &impl->faults.proof.dirty;
  // Protected does not imply original if installation was already modified.
  // Such a binding retains the complete manual comparison, including pages
  // whose native entry prefix happens to match.
  // Overlapping banks also need manual comparison: a fault in the first bank
  // could unprotect storage whose second-bank page record still says clean.
  const auto ram_address = reinterpret_cast<std::uintptr_t>(memory.ram);
  const auto spr_address = reinterpret_cast<std::uintptr_t>(memory.scratchpad);
  const bool disjoint =
      ram_address < spr_address
          ? spr_address - ram_address >= REEMOTION_STUB_RAM_BYTES
          : ram_address - spr_address >= REEMOTION_STUB_SPR_BYTES;
  if (!impl->coverage.empty() && !impl->state.manual && disjoint) {
    auto &pages = impl->faults.proof;
    pages.memory = &memory;
    pages.mapping = impl->coverage_mapping;
    pages.mapping_identity = impl->coverage_identity;
    pages.backing[0] = memory.ram;
    pages.backing[1] = memory.scratchpad;
    for (auto value = std::size_t(page); value > 1; value >>= 1)
      ++pages.page_shift;
    for (unsigned bank = 0; bank < 2; ++bank) {
      pages.pages[bank] = impl->faults.pages[bank];
      pages.page_count[bank] = impl->faults.size[bank] / page;
    }
    impl->state.reserved = REEMOTION_EE_CODE_PAGES_V1;
  }
  active_pages = &impl->faults;
  impl->installed = true;
  auto result = std::unique_ptr<EeCodeCache>(new EeCodeCache(std::move(impl)));
  for (const auto &candidate : result->impl_->entries)
    if (!candidate.block->relative && !result->impl_->protect(*candidate.block))
      return failure(io_error("Cannot protect EE native instruction pages"));
  for (const auto &proof : result->impl_->coverage) {
    const auto &r = proof.range;
    for (auto p = r.begin / result->impl_->faults.page;
         p <= (r.end - 1) / result->impl_->faults.page; ++p) {
      auto &flag = result->impl_->faults.pages[r.bank - 1][p];
      if (!flag) {
        if (::mprotect(result->impl_->faults.base[r.bank - 1] +
                           p * result->impl_->faults.page,
                       result->impl_->faults.page, PROT_READ) != 0)
          return failure(
              io_error("Cannot protect complete EE instruction coverage"));
        flag = 1;
      }
    }
  }
  return result;
}
const EeCodeBlock *EeCodeCache::find(std::uint32_t pc, std::uint32_t stage) {
  impl_->observe();
  const auto key = std::pair(pc, stage);
  auto entry = std::lower_bound(impl_->entries.begin(), impl_->entries.end(),
                                key, [](const auto &candidate, const auto &k) {
                                  return std::pair(candidate.block->pc,
                                                   candidate.block->stage) < k;
                                });
  for (; entry != impl_->entries.end(); ++entry) {
    const auto &b = *entry->block;
    if (b.pc != pc || b.stage != stage)
      break;
    if (!b.relative && impl_->matches(*entry))
      return impl_->protect(b) ? &b : nullptr;
  }
  if (!impl_->has_relative)
    return nullptr;
  for (const auto &candidate : impl_->entries) {
    const auto &b = *candidate.block;
    if (b.relative && b.stage == stage && impl_->matches(candidate, pc))
      return impl_->protect(b, pc - b.pc) ? &b : nullptr;
  }
  return nullptr;
}
const EeCodeBlock *EeCodeCache::find(std::uint32_t pc) {
  return find(pc, impl_->memory.mapping->stage);
}
bool EeCodeCache::valid(std::uint32_t image, std::uint32_t pc) {
  return impl_->state.validate(impl_.get(), image, pc) == 0;
}
std::uint32_t EeCodeCache::execute(const EeCodeBlock &block,
                                   ReEmotionMachineV1 &machine,
                                   ReEmotionEeContextV1 &cpu) {
  if (machine.memory != &impl_->memory || cpu.control_flags ||
      find(cpu.pc) != &block)
    return REEMOTION_RUNTIME_DISPATCH;
  const bool unverified = !impl_->coverage.empty() && !impl_->certified();
  if (unverified) {
    ++impl_->unverified_active;
    impl_->state.manual = 1;
  }
  struct Invocation {
    Impl &owner;
    bool unverified;
    ~Invocation() {
      if (unverified)
        --owner.unverified_active;
    }
  } invocation{*impl_, unverified};
  impl_->rearm();
  if (!block.relative)
    return block.entry(&machine, &cpu);
  const ReEmotionEeBindingV1 binding{
      cpu.pc - block.pc, static_cast<std::uint32_t>(block.source.size()),
      block.pc, impl_->memory.mapping->stage};
  return block.relative_entry(&machine, &cpu, &binding);
}
Result<void> EeCodeCache::prepare_write(std::uint32_t bank,
                                        std::uint32_t offset,
                                        std::uint32_t bytes) {
  if (bank < 1 || bank > 2 || offset > impl_->faults.size[bank - 1] ||
      bytes > impl_->faults.size[bank - 1] - offset)
    return failure(Error{{}, "Code-write preparation outside guest backing"});
  if (!bytes)
    return {};
  for (auto p = offset / impl_->faults.page;
       p <= (offset + bytes - 1) / impl_->faults.page; ++p) {
    auto &flag = impl_->faults.pages[bank - 1][p];
    if (flag == 1) {
      if (::mprotect(impl_->faults.base[bank - 1] + p * impl_->faults.page,
                     impl_->faults.page, PROT_READ | PROT_WRITE) != 0)
        return failure(io_error("Cannot prepare guest code write"));
      flag = 2;
      impl_->faults.proof.dirty = 1;
    }
  }
  impl_->observe();
  return {};
}
ReEmotionEeCodeStateV1 &EeCodeCache::state() noexcept { return impl_->state; }
std::uint32_t code_fingerprint(CodeFingerprint algorithm,
                               std::span<const std::byte> bytes) noexcept {
  return algorithm == CodeFingerprint::crc32c ? guest_crc32c(bytes) : 0;
}
} // namespace reemotion::runtime
