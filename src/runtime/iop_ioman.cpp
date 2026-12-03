#include "iop_state.hpp"
#include <algorithm>

namespace reemotion::runtime {
Result<void> IopRuntime::Impl::ioman(Thread &t, std::uint32_t ordinal) {
  const auto a = t.cpu.gpr[4], b = t.cpu.gpr[5], c = t.cpu.gpr[6];
  const auto done = [&](std::uint32_t value) -> Result<void> {
    return_from(t, value);
    return {};
  };
  const auto unsupported = [] {
    return failure(iop_error("Unsupported IOP IOMAN file operation"));
  };
  if (t.driver_call)
    return unsupported();
  if (ordinal < 4 || ordinal > 8)
    return unsupported();
  std::uint32_t fd = a, operation{};
  DriverCall::Kind kind = DriverCall::Kind::file;
  if (ordinal == 4) {
    auto path = string(a);
    if (!path)
      return failure(path.error());
    fd = 3;
    while (files.contains(fd) && fd < 67)
      ++fd;
    if (fd == 67)
      return done(UINT32_MAX);
    File file;
    const auto colon = path->find(':');
    auto end = colon;
    std::uint32_t unit{};
    if (colon != std::string::npos) {
      while (end && (*path)[end - 1] >= '0' && (*path)[end - 1] <= '9')
        --end;
      for (auto n = end; n < colon; ++n) {
        unit = unit * 10 + ((*path)[n] - '0');
        if (unit > 255)
          return done(UINT32_MAX);
      }
    }
    const auto driver = colon == std::string::npos
                            ? drivers.end()
                            : drivers.find(path->substr(0, end));
    if (driver == drivers.end()) {
      const auto host = host_files->open(*path, b);
      if (host < 0)
        return done(host);
      file.host = host;
      files.emplace(fd, std::move(file));
      return done(fd);
    }
    if (!file_records) {
      auto records = allocate(64 * 16);
      if (!records)
        return failure(records.error());
      file_records = *records;
    }
    file.driver = driver->second;
    file.name = driver->first;
    file.record = file_records + (fd - 3) * 16;
    iop_put(ram, file.record, b);
    iop_put(ram, file.record + 4, unit);
    iop_put(ram, file.record + 8, file.driver.address);
    iop_put(ram, file.record + 12, 0);
    files.emplace(fd, std::move(file));
    t.cpu.gpr[5] = a + colon + 1;
    t.cpu.gpr[6] = b;
    operation = 3;
    kind = DriverCall::Kind::open;
  } else {
    auto file = files.find(fd);
    if (file == files.end())
      return done(UINT32_MAX);
    if (file->second.pending)
      return done(UINT32_MAX);
    if (ordinal == 6 || ordinal == 7) {
      if (c > 1024 * 1024 || !memory(b, c))
        return unsupported();
    }
    if (file->second.host >= 0) {
      const auto host = file->second.host;
      if (ordinal == 5) {
        const auto value = host_files->close(host);
        if (value >= 0)
          files.erase(file);
        return done(value);
      }
      if (ordinal == 6) {
        auto read = host_files->read(host, c);
        if (read.result >= 0) {
          auto target = memory(b, read.bytes.size());
          if (!target)
            return failure(target.error());
          std::copy(read.bytes.begin(), read.bytes.end(), target->begin());
        }
        return done(read.result);
      }
      if (ordinal == 7)
        return done(host_files->write(host, *memory(b, c)));
      return done(static_cast<std::uint32_t>(
          host_files->seek(host, static_cast<std::int32_t>(b), c)));
    }
    operation = ordinal == 5 ? 4 : ordinal == 6 ? 5 : ordinal == 7 ? 6 : 7;
    if (ordinal == 5)
      kind = DriverCall::Kind::close;
  }
  auto &file = files.at(fd);
  const auto table = memory(file.driver.operations + operation * 4, 4);
  const auto target = table ? iop_get(*table) : 0;
  if (!target || (target & 3) || !memory(target, 4)) {
    if (kind == DriverCall::Kind::open) {
      std::fill_n(ram.begin() + file.record, 16, std::byte{});
      files.erase(fd);
    }
    return done(UINT32_MAX);
  }
  file.pending = true;
  const auto caller_gp = t.cpu.load_pending && t.cpu.load_reg == 28
                             ? t.cpu.load_value
                             : t.cpu.gpr[28];
  t.driver_call =
      DriverCall{kind, file.name, file.driver, t.cpu.gpr[31], fd, caller_gp};
  const auto argument1 = t.cpu.gpr[5], argument2 = t.cpu.gpr[6];
  return_from(t, 0);
  t.cpu.gpr[5] = argument1;
  t.cpu.gpr[6] = argument2;
  t.cpu.gpr[28] = modules.at(file.driver.module).info.gp;
  t.cpu.gpr[4] = file.record;
  t.cpu.pc = target;
  t.cpu.gpr[31] = driver_return;
  return {};
}
} // namespace reemotion::runtime
