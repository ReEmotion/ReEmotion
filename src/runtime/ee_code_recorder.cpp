#include "ee_code_recorder.hpp"
#include "../aot/stub/static_mapping.h"
#include "reemotion/interpreter/ee_interpreter.hpp"
#include "reemotion/support/file_io.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace reemotion::runtime {
Result<EeCodeRecorder>
EeCodeRecorder::create(const GuestImage &image,
                       const EeCodeCaptureOptions &options) {
  if (support::memory_hash_backend() != support::MemoryHashBackend::gxhash128)
    return failure(
        Error{{}, "Runtime requires host AES support for GxHash128"});
  auto o = options;
  if (o.directory.empty())
    o.directory = "ee";
  if (o.directory.empty() ||
      o.directory.native().find('\0') != std::string::npos || !o.max_records ||
      o.max_records > support::ee_capture_max_records || !o.max_bytes ||
      o.max_bytes > support::ee_capture_max_bytes || o.block_bytes < 4 ||
      (o.block_bytes & 3) ||
      o.block_bytes > support::ee_capture_max_block_bytes)
    return failure(Error{{}, "Invalid EE code capture path or limits"});
  std::error_code ec;
  if (!std::filesystem::is_directory(o.directory.parent_path().empty()
                                         ? std::filesystem::path(".")
                                         : o.directory.parent_path(),
                                     ec))
    return failure(Error{ec, "EE code capture output parent must exist"});
  std::filesystem::create_directory(o.directory, ec);
  if (ec || !std::filesystem::is_directory(o.directory, ec))
    return failure(Error{ec, "Cannot create EE code capture directory"});
  EeCodeRecorder r;
  r.options_ = o;
  r.capture_.mapping_identity = mapping_identity(image.mapping);
  r.capture_.semantic_profile = image.semantic_profile_id;
  r.capture_.timing_profile = image.timing_profile_id;
  r.capture_.startup_entry = image.entry_pc;
  r.capture_.elf_hash = image.elf_hash;
  return r;
}
std::uint64_t EeCodeRecorder::fetched(const ReEmotionEeContextV1 &c,
                                      std::uint32_t encoding) {
  if (!memory_ || !memory_->mapping)
    return 0;
  const auto stage = memory_->mapping->stage;
  auto word = [](std::span<const std::byte> b) {
    std::uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i)
      v |= std::uint32_t(std::to_integer<unsigned char>(b[i])) << (8 * i);
    return v;
  };
  if (active_ < capture_.records.size() && active_context_ == &c &&
      active_stage_ == stage && c.pc == next_) {
    const auto &r = capture_.records[active_];
    if (c.pc >= r.pc && std::uint64_t(c.pc - r.pc) + 4 <= r.bytes.size() &&
        word(std::span(r.bytes).subspan(c.pc - r.pc, 4)) == encoding) {
      next_ = c.pc + 4;
      return 0;
    }
  }
  active_ = UINT32_MAX;
  // A resumed slot is not a standalone normal-entry contract. Its next
  // normalized destination will be observed separately without replay.
  if (c.control_flags)
    return 0;
  support::EeCapturedCode r;
  r.pc = c.pc;
  r.stage = stage;
  r.bank = reemotion_view_address(memory_, c.pc, 4, 1, &r.offset);
  if (r.bank != 1 && r.bank != 2)
    return 0;
  const auto *backing = r.bank == 1 ? memory_->ram : memory_->scratchpad;
  const auto limit = std::min(options_.block_bytes, 4096U - (c.pc & 4095));
  bool slot = false;
  for (std::uint32_t n = 0; n < limit; n += 4) {
    std::uint32_t offset{};
    const auto pc = std::uint64_t(c.pc) + n;
    if (pc > UINT32_MAX ||
        reemotion_view_address(memory_, pc, 4, 1, &offset) != r.bank ||
        offset != r.offset + n)
      break;
    const auto bytes =
        std::span(reinterpret_cast<const std::byte *>(backing + offset), 4);
    auto decoded = ps2::decode_ee_bytes(bytes, static_cast<std::uint32_t>(pc));
    if (!decoded || !interpreter::supports_opcode(decoded->opcode) ||
        (slot && ps2::ee_has_delay_slot(decoded->opcode)))
      break;
    r.bytes.insert(r.bytes.end(), bytes.begin(), bytes.end());
    if (slot || decoded->opcode == ps2::EeOpcode::SYSCALL ||
        decoded->opcode == ps2::EeOpcode::ERET ||
        decoded->opcode == ps2::EeOpcode::BREAK)
      break;
    slot = ps2::ee_has_delay_slot(decoded->opcode);
  }
  if (r.bytes.empty() || word(r.bytes) != encoding)
    return 0;
  r.hash = support::memory_hash(r.bytes);
  const Key key{r.pc,
                r.stage,
                r.bank,
                r.offset,
                static_cast<std::uint32_t>(r.bytes.size()),
                r.hash.low64,
                r.hash.high64};
  const auto found = versions_.find(key);
  if (found != versions_.end()) {
    active_ = found->second;
  } else {
    if (capture_.records.size() >= options_.max_records ||
        r.bytes.size() > options_.max_bytes - bytes_) {
      capture_.truncated = true;
      return 0;
    }
    active_ = static_cast<std::uint32_t>(capture_.records.size());
    bytes_ += r.bytes.size();
    capture_.records.push_back(std::move(r));
    versions_.emplace(key, active_);
  }
  active_context_ = &c; // Identity only; never dereferenced or serialized.
  active_stage_ = stage;
  next_ = c.pc + 4;
  return std::uint64_t(active_) + 1;
}
void EeCodeRecorder::retired(std::uint64_t token) {
  if (token && token <= capture_.records.size()) {
    auto &count = capture_.records[token - 1].retired_entries;
    if (count != UINT64_MAX)
      ++count;
  }
}
Result<EeCodeCaptureStats> EeCodeRecorder::publish() const {
  EeCodeCaptureStats stats{0, 0, capture_.truncated, options_.directory, {}};
  auto lock = support::file_io::DirectoryLock::acquire(options_.directory);
  if (!lock)
    return failure(lock.error());
  for (const auto &record : capture_.records) {
    if (!record.retired_entries)
      continue;
    const auto path =
        options_.directory / (support::memory_hash_name(record.hash) + ".ee");
    support::EeCodeFile file{record.hash, record.bytes, {}};
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
      return failure(Error{ec, "Cannot inspect EE code file"});
    if (std::filesystem::exists(status)) {
      if (!std::filesystem::is_regular_file(status))
        return failure(Error{{}, "Invalid EE code file type"});
      auto data = support::file_io::read(path);
      if (!data)
        return failure(data.error());
      auto previous = support::parse_ee_code_file(*data);
      if (!previous)
        return failure(previous.error());
      if (previous->hash != record.hash ||
          previous->bytes.size() != record.bytes.size())
        return failure(Error{{}, "EE code filename/source identity mismatch"});
      file = std::move(*previous);
    }
    const auto origin = support::ee_code_origin(capture_, record);
    auto found = std::find_if(
        file.origins.begin(), file.origins.end(),
        [&](const auto &o) { return support::same_ee_code_origin(o, origin); });
    if (found == file.origins.end()) {
      if (file.origins.size() >= support::ee_code_max_origins)
        return failure(Error{{}, "EE code origin limit exceeded"});
      file.origins.push_back(origin);
    } else {
      // Evidence is an observed lower bound, not a cumulative profiler counter.
      found->retired_entries =
          std::max(found->retired_entries, origin.retired_entries);
      found->truncated |= origin.truncated;
    }
    auto bytes = support::encode_ee_code_file(file);
    if (!bytes)
      return failure(bytes.error());
    auto result = support::file_io::publish(path, *bytes);
    if (!result)
      return failure(result.error());
    if (std::find(stats.paths.begin(), stats.paths.end(), path) ==
        stats.paths.end())
      stats.paths.push_back(path);
    ++stats.records;
    stats.bytes += record.bytes.size();
  }
  return stats;
}
} // namespace reemotion::runtime
