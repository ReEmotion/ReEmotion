#include "iop_kernel_cycles.hpp"
#include "iop_state.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/profiling_trace.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace reemotion::runtime {
Result<void> IopRuntime::Impl::invoke(Thread &t, const Gate &gate,
                                      std::uint32_t &cycles) {
  cycles = 1; // Unmeasured HLE paths and real guest providers retain admission.
#if REEMOTION_ENABLE_PROFILING
  // The binary import identity is the literal eight-byte PS2 library name.
  std::uint64_t profile_library_identity = 0;
  for (std::size_t n = 0; n < gate.library.size() && n < 8; ++n)
    profile_library_identity |=
        std::uint64_t(static_cast<unsigned char>(gate.library[n])) << (n * 8);
  profiling::SegmentScope segment(profiling::PointKind::iop_import,
                                  profile_library_identity, gate.ordinal);
#endif
  const auto a = t.cpu.gpr[4], b = t.cpu.gpr[5], c = t.cpu.gpr[6],
             d = t.cpu.gpr[7], ordinal = gate.ordinal;
  auto done = [&](std::uint32_t value = 0,
                  std::uint32_t charge = 1) -> Result<void> {
    cycles = charge;
    return_from(t, value);
    return {};
  };
  auto unsupported = [&]() -> Result<void> {
    return failure(iop_error("Unsupported IOP import " + gate.library + "/" +
                             std::to_string(gate.version) + ":" +
                             std::to_string(ordinal)));
  };
  if (const auto found = libraries.find(gate.library);
      found != libraries.end()) {
    const auto &library = found->second.table;
    const auto version = iop_get(ram, library.address + 8) & 0xffff;
    if ((version >> 8) != (gate.version >> 8) || version < gate.version ||
        ordinal >= library.functions.size())
      return unsupported();
    const auto target = iop_get(ram, library.address + 20 + ordinal * 4);
    if (!target || (target & 3) || !memory(target, 4))
      return unsupported();
    t.cpu.pc = target;
    return {};
  }
  if ((gate.version >> 8) != 1)
    return unsupported();
  if (t.callback && gate.library != "sysclib" && gate.library != "intrman" &&
      gate.library != "dmacman" && gate.library != "sifman" &&
      gate.library != "timrman" &&
      !(gate.library == "sysmem" && ordinal == 14) &&
      !(gate.library == "cdvdman" &&
        (ordinal == 6 || ordinal == 7 || ordinal == 8 || ordinal == 11 ||
         ordinal == 12 || ordinal == 13 || ordinal == 28 || ordinal == 37)) &&
      !(gate.library == "thbase" &&
        (ordinal == 25 || ordinal == 26 || ordinal == 34 ||
         (ordinal >= 35 && ordinal <= 40))) &&
      !(gate.library == "thsemap" && (ordinal == 6 || ordinal == 7)) &&
      !(gate.library == "thevent" && (ordinal == 6 || ordinal == 7)))
    return unsupported();
  if (gate.library == "vblank") {
    if (ordinal == 8) {
      if (a > 1 || b > 128 || !c || (c & 3) || !memory(c, 4))
        return unsupported();
      std::uint32_t owner{};
      const auto pc = c >= 0x80000000 && c < 0xc0000000 ? c & 0x1fffffff : c;
      for (const auto &[id, module] : modules)
        for (const auto &segment : module.image.segments)
          if ((segment.flags & 4) && pc >= module.info.base + segment.address &&
              std::uint64_t(pc - module.info.base - segment.address) + 4 <=
                  segment.bytes.size())
            owner = id;
      if (!owner)
        return unsupported();
      for (const auto &slot : vblank_handlers)
        if (slot && slot->phase == a && slot->entry == c)
          return done(UINT32_MAX);
      auto free = std::find_if(vblank_handlers.begin(), vblank_handlers.end(),
                               [](const auto &slot) { return !slot; });
      if (free == vblank_handlers.end() || next_vblank_generation == UINT64_MAX)
        return done(UINT32_MAX);
      *free = VblankHandler{a, b, c, d, owner, ++next_vblank_generation};
      return done(0);
    }
    if (ordinal == 9) {
      if (a > 1)
        return unsupported();
      for (auto &slot : vblank_handlers)
        if (slot && slot->phase == a && slot->entry == b) {
          slot.reset();
          return done(0);
        }
      return done(UINT32_MAX);
    }
    return unsupported();
  }
  if (gate.library == "ioman" && (ordinal == 20 || ordinal == 21)) {
    if (t.driver_call)
      return unsupported();
    Driver driver;
    std::string name;
    if (ordinal == 20) {
      auto descriptor = memory(a, 20);
      if (!descriptor || (a & 3))
        return unsupported();
      auto parsed = string(iop_get(*descriptor), 32);
      if (!parsed || parsed->empty() || parsed->find(':') != std::string::npos)
        return unsupported();
      name = std::move(*parsed);
      if (drivers.contains(name))
        return done(UINT32_MAX);
      driver = {t.module, a, iop_get(*descriptor, 16)};
    } else {
      auto parsed = string(a, 32);
      if (!parsed)
        return unsupported();
      name = std::move(*parsed);
      const auto found = drivers.find(name);
      if (found == drivers.end())
        return done(UINT32_MAX);
      driver = found->second;
      for (const auto &[fd, file] : files)
        if (file.name == name)
          return done(UINT32_MAX);
    }
    for (const auto &[id, other] : threads)
      if (other.driver_call && other.driver_call->name == name)
        return done(UINT32_MAX);
    auto operations = memory(driver.operations, 8);
    if (!operations || (driver.operations & 3))
      return unsupported();
    const auto target = iop_get(*operations, ordinal == 20 ? 0 : 4);
    if (!target || (target & 3) || !memory(target, 4))
      return unsupported();
    // Resume through an owner return gate, not a recursive interpreter call.
    // Registration/removal commits only when the guest callback succeeds.
    const auto caller_gp = t.cpu.load_pending && t.cpu.load_reg == 28
                               ? t.cpu.load_value
                               : t.cpu.gpr[28];
    t.driver_call = DriverCall{ordinal == 21 ? DriverCall::Kind::deinit
                                             : DriverCall::Kind::init,
                               std::move(name),
                               driver,
                               t.cpu.gpr[31],
                               0,
                               caller_gp};
    return_from(t, 0);
    t.cpu.pc = target;
    t.cpu.gpr[4] = driver.address;
    t.cpu.gpr[28] = modules.at(driver.module).info.gp;
    t.cpu.gpr[31] = driver_return;
    return {};
  }
  if (gate.library == "ioman")
    return ioman(t, ordinal);
  if (gate.library == "cdvdman") {
    if (ordinal == 24 || ordinal == 51) {
      auto clock = memory(a, 8);
      if (!clock || !a)
        return unsupported();
      return done(
          read_cdvd_clock(std::span<std::byte, 8>(clock->data(), 8)) ? 1 : 0);
    }
    const auto &disc = drive->image;
    auto &cdvd_initialized = drive->initialized;
    auto &cdvd_error = drive->error;
    if (ordinal == 37) {
      const auto previous = cdvd_callback ? cdvd_callback->entry : 0;
      if (!a) {
        cdvd_callback.reset();
        return done(previous);
      }
      if ((a & 3) || !memory(a, 4) || next_cdvd_generation == UINT64_MAX)
        return unsupported();
      const auto pc = a >= 0x80000000 && a < 0xc0000000 ? a & 0x1fffffff : a;
      std::uint32_t owner{};
      for (const auto &[id, module] : modules)
        for (const auto &segment : module.image.segments)
          if ((segment.flags & 4) && pc >= module.info.base + segment.address &&
              std::uint64_t(pc - module.info.base - segment.address) + 4 <=
                  segment.bytes.size())
            owner = id;
      if (!owner)
        return unsupported();
      cdvd_callback = VblankHandler{
          0, 0, a, 0, owner, ++next_cdvd_generation, 0, CallbackKind::cdvd};
      return done(previous);
    }
    if (ordinal == 56) {
      if (!a || a > 512 || (c & 3))
        return unsupported();
      auto buffer = memory(c, a * 2048);
      if (!buffer || !c)
        return unsupported();
      return done(drive->stream_init(*buffer, b));
    }
    if (ordinal == 59) {
      if (b) {
        auto mode = memory(b, 4);
        if (!mode || (*mode)[2] != std::byte{})
          return unsupported();
      }
      return done(drive->stream_start(a, ticks));
    }
    if (ordinal == 58 || ordinal == 77)
      return done(drive->stream_seek(a, ticks));
    if (ordinal == 60)
      return done(drive->stream_stat());
    if (ordinal == 67)
      return done(drive->stream_pause(ticks));
    if (ordinal == 68)
      return done(drive->stream_resume(ticks));
    if (ordinal == 61) {
      drive->stream_stop();
      return done(1);
    }
    if (ordinal == 57) {
      if (a > 512 || c > 1 || (b & 3) || (d & 3))
        return unsupported();
      auto output = memory(b, a * 2048);
      auto error_out = memory(d, d ? 4 : 0);
      if (!output || !error_out || (a && !b) ||
          drive->stream_overlaps(*output) || drive->stream_overlaps(*error_out))
        return unsupported();
      if (d && a) {
        const auto target = reinterpret_cast<std::uintptr_t>(output->data());
        const auto status = reinterpret_cast<std::uintptr_t>(error_out->data());
        if (target <= status ? status - target < output->size()
                             : target - status < 4)
          return unsupported(); // Compare backing, including KSEG aliases.
      }
      auto data = drive->stream_read(a, ticks); // STMNBLK sees only ready data.
      if (!data) {
        if (d)
          iop_put(*error_out, 0, cdvd_error ? cdvd_error : 0x12);
        return done(0);
      }
      std::copy(data->begin(), data->end(), output->begin());
      if (d)
        iop_put(*error_out, 0, cdvd_error);
      const auto received = static_cast<std::uint32_t>(data->size() / 2048);
      if (c == 1 && received < a && !cdvd_error) {
        // Store continuation in the stable guest-thread record, never block
        // or advance the host owner here. Partial writes remain accepted.
        t.stream_read =
            Thread::StreamRead{b, a, received, d, drive->generation()};
        return_from(t, 0);
        set_wait(t, Wait::cdvd_stream);
        return {};
      }
      return done(received);
    }
    if (ordinal == 4) {
      if (a != 0 && a != 1 && a != 5)
        return unsupported();
      if (drive->busy())
        return done(0);
      drive->reset();
      cdvd_initialized = a != 5;
      cdvd_error = disc ? 0 : 0x12;
      // Service initialization is independent of inserted media.
      return done(1);
    }
    if (ordinal == 6) {
      if (!disc || !cdvd_initialized || !c)
        return done(0);
      if (d) {
        auto mode = memory(d, 4);
        if (!mode || (*mode)[2] != std::byte{})
          return unsupported();
      }
      const auto bytes = std::uint64_t(b) * 2048;
      if (bytes > (1U << 20))
        return unsupported();
      auto target = memory(c, bytes);
      if (!target)
        return failure(target.error());
      if (drive->stream_overlaps(*target))
        return unsupported();
      return done(drive->begin_read(a, b, c, ticks));
    }
    if (ordinal == 10 || ordinal == 84) {
      auto target = memory(a, 32);
      auto path = string(b);
      if (!target || !path)
        return unsupported();
      if (!disc || !cdvd_initialized || (ordinal == 84 && c))
        return done(0);
      auto entry = disc->find(*path);
      if (!entry || entry->directory)
        return done(0);
      std::array<std::byte, 32> info{};
      iop_put(info, 0, entry->lsn);
      iop_put(info, 4, entry->size);
      std::memcpy(info.data() + 8, entry->name.data(),
                  std::min<std::size_t>(16, entry->name.size()));
      std::copy(info.begin(), info.end(), target->begin());
      return done(1);
    }
    if (ordinal == 12)
      return done(disc ? 0x14 : 0);
    if (ordinal == 20 || ordinal == 5)
      return done(disc && cdvd_initialized);
    if (ordinal == 7)
      return done(drive->begin_seek(a, ticks));
    if (ordinal == 8)
      return done(cdvd_error);
    if (ordinal == 11) {
      if (a != 0 && a != 1 && a != 0x10 && a != 0x11)
        return unsupported();
      if ((a & 1) == 0 && drive->busy()) {
        if (t.callback)
          return unsupported();
        set_wait(t, Wait::cdvd);
      }
      return done((a & 1) && drive->busy());
    }
    if (ordinal == 28)
      return done(disc && cdvd_initialized ? (drive->busy() ? 6 : 0x0a) : 0);
    if (ordinal == 13)
      return done(disc && cdvd_initialized ? 2 : 6);
    if (ordinal == 75) {
      if (a != 1 && a != 2)
        return unsupported();
      return done(disc && cdvd_initialized);
    }
  }
  if (gate.library == "sifman" && (ordinal == 5 || ordinal == 6)) {
    if (ordinal == 5)
      sif_initialized = true;
    else
      sif_chain_enabled = true;
    // Both SDK entrypoints are void; neither claims a completed DMA or peer.
    return done(t.cpu.gpr[2]);
  }
  if (gate.library == "sifman" && ordinal == 29) {
    unsigned address{};
    const auto status = mmio.read
                            ? mmio.read(mmio.owner, 0x1d000010, 4, &address)
                            : REEMOTION_RUNTIME_UNSUPPORTED;
    return done(status == 0 && address != 0);
  }
  if (gate.library == "sifman" && ordinal == 8)
    return done(sif_dma_pending.contains(a) ? 0 : UINT32_MAX);
  if (gate.library == "sifman" && ordinal == 7) {
    if (!b || b > 128 || (a & 3) || next_sif_dma > INT32_MAX)
      return done(0);
    auto descriptors = memory(a, b * 16);
    if (!descriptors)
      return unsupported();
    IopSifDma batch;
    std::uint32_t total{};
    for (std::uint32_t i = 0; i < b; ++i) {
      const auto record = descriptors->subspan(i * 16, 16);
      auto destination = iop_get(record, 4);
      if (destination >= 0x20000000 && destination < 0x22000000)
        destination -= 0x20000000;
      if (destination >= 0x80000000 && destination < 0xc0000000)
        destination &= 0x1fffffff;
      const auto bytes = iop_get(record, 8), attributes = iop_get(record, 12);
      // This capability transfers ordinary data. Packet interrupts, scratchpad,
      // callbacks and reverse DMA require their own actual execution paths.
      if (attributes || bytes > (1u << 20) || destination > 0x02000000 ||
          bytes > 0x02000000 - destination || total > (4u << 20) - bytes)
        return unsupported();
      auto source = memory(iop_get(record), bytes);
      if (!source)
        return unsupported();
      if (bytes)
        batch.writes.push_back({destination, {source->begin(), source->end()}});
      total += bytes;
    }
    if (sif_dma_pending.size() == 128 || total > (4u << 20) - sif_dma_bytes)
      return done(0); // No admission and no effects; guest may retry.
    batch.id = next_sif_dma++;
    sif_dma_pending.emplace(batch.id, total);
    sif_dma_bytes += total;
    const auto id = batch.id;
    sif_dma.push_back(std::move(batch));
    return done(id);
  }
  if (gate.library == "timrman") {
    if (ordinal == 4)
      return done(counters.allocate(a, b, c));
    if (ordinal == 5)
      return done(counters.refer(a, b, c, d));
    if (ordinal == 6)
      return done(counters.release(a) ? 0 : UINT32_MAX);
    if (!counters.allocated(a))
      return done(UINT32_MAX);
    if (ordinal == 16)
      return done(IopCounters::lines[a - 1]);
    const auto base = IopCounters::address(a - 1);
    if (ordinal == 7 || ordinal == 9 || ordinal == 11) {
      if (ordinal == 11 && counters.write(base, 4, 0))
        return unsupported();
      if (counters.write(base + (ordinal == 7   ? 4
                                 : ordinal == 9 ? 0
                                                : 8),
                         4, b))
        return unsupported();
      return done(t.cpu.gpr[2]); // SDK setters are void.
    }
    if (ordinal == 8 || ordinal == 10 || ordinal == 12) {
      std::uint32_t value{};
      if (counters.read(base + (ordinal == 8    ? 4
                                : ordinal == 10 ? 0
                                                : 8),
                        4, value))
        return unsupported();
      return done(value);
    }
    return unsupported();
  }
  if (gate.library == "modload" && ordinal == 13) {
    if (a && ((a & 3) || !memory(a, 4)))
      return unsupported();
    check_kelf_path = a;
    return done(t.cpu.gpr[2]);
  }
  if (gate.library == "secrman" && (ordinal == 4 || ordinal == 5)) {
    if (a && ((a & 3) || !memory(a, 4)))
      return unsupported();
    security_handlers[ordinal - 4] = a;
    return done(t.cpu.gpr[2]); // Both registration methods are void.
  }
  if (gate.library == "secrman" && ordinal == 20)
    return done(
        0); // AuthDongle: no dongle; distinct from a virtual memory card.
  if (gate.library == "secrman" && ordinal == 6) {
    // HLE virtual-card admission, like Play!'s AuthCard provider. This is not
    // a cryptographic MagicGate implementation or KELF authentication.
    // MCMAN passes the SIO2 memory-card connector IDs2/3, not pad IDs0/1.
    const auto accepted =
        a >= 2 && a <= 3 && b == 0 && hardware.card_connected(a - 2);
    support::log(support::LogLevel::debug, "memory-card",
                 "AuthCard port={} slot={} device={} accepted={}", a, b, c,
                 accepted);
    return done(accepted ? 1 : 0);
  }
  if ((gate.library == "stdio" && (ordinal == 4 || ordinal == 7)) ||
      (gate.library == "sysmem" && ordinal == 14)) {
    auto format = string(a);
    if (!format)
      return failure(format.error());
    std::string output;
    unsigned argument = 1;
    // O32 arguments continue at sp+16 after a0..a3. Never forward guest
    // addresses or an unchecked guest format to the host variadic ABI.
    auto next = [&]() -> Result<unsigned> {
      const auto index = argument++;
      if (index < 4)
        return t.cpu.gpr[4 + index];
      const auto at = std::uint64_t(t.cpu.gpr[29]) + index * 4;
      if (at > UINT32_MAX || (at & 3))
        return failure(iop_error("Invalid IOP printf argument address"));
      auto value = memory(at, 4);
      if (!value)
        return failure(value.error());
      return iop_get(*value);
    };
    for (std::size_t n = 0; n < format->size(); ++n) {
      if (output.size() >= 4096)
        return failure(iop_error("IOP console output exceeds its limit"));
      if (ordinal == 7 || (*format)[n] != '%') {
        output += (*format)[n];
        continue;
      }
      if (++n == format->size())
        return unsupported();
      if ((*format)[n] == '%') {
        output += '%';
        continue;
      }
      std::string spec = "%";
      while (n < format->size() && std::strchr("-+ #0", (*format)[n]))
        spec += (*format)[n++];
      auto digits = [&]() {
        unsigned value = 0;
        while (n < format->size() && (*format)[n] >= '0' &&
               (*format)[n] <= '9') {
          value = value * 10 + ((*format)[n] - '0');
          if (value > 4096)
            return false;
          spec += (*format)[n++];
        }
        return true;
      };
      if (!digits())
        return unsupported();
      if (n < format->size() && (*format)[n] == '.') {
        spec += (*format)[n++];
        if (!digits())
          return unsupported();
      }
      if (spec.size() > 32 || n == format->size())
        return unsupported();
      // An IOP long is 32 bits, like int. Other length modifiers and %n
      // require separate semantics and are deliberately unsupported.
      const bool long_integer = (*format)[n] == 'l';
      if (long_integer && ++n == format->size())
        return unsupported();
      const auto type = (*format)[n];
      if (!std::strchr("diuxXocsp", type) ||
          (long_integer && !std::strchr("diuxXo", type)))
        return unsupported();
      auto value = next();
      if (!value)
        return failure(value.error());
      spec += type == 'p' ? 'x' : type;
      std::array<char, 4096> buffer{};
      int count;
      if (type == 's') {
        auto text = string(*value);
        if (!text)
          return failure(text.error());
        count = std::snprintf(buffer.data(), buffer.size(), spec.c_str(),
                              text->c_str());
      } else if (type == 'd' || type == 'i' || type == 'c') {
        count = std::snprintf(buffer.data(), buffer.size(), spec.c_str(),
                              static_cast<std::int32_t>(*value));
      } else {
        count =
            std::snprintf(buffer.data(), buffer.size(), spec.c_str(), *value);
      }
      if (count < 0 || unsigned(count) >= buffer.size() ||
          output.size() + count > 4096)
        return failure(iop_error("IOP console output exceeds its limit"));
      output.append(buffer.data(), count);
    }
    support::log(support::LogLevel::info, "iop-console", "{}", output);
    return done(ordinal == 7 ? 0 : output.size());
  }
  if (gate.library == "sysmem") {
    if (ordinal == 4) {
      if (a > 2)
        return unsupported();
      auto fixed = a == 2 ? c : 0;
      if (a == 1) {
        if (!b || b > ram.size() - 0x10000)
          return done(0);
        const auto size = (b + 255) & ~255u;
        unsigned end = ram.size();
        bool fits = false;
        for (auto it = allocations.rbegin(); it != allocations.rend(); ++it) {
          if (end >= it->first + it->second &&
              end - it->first - it->second >= size) {
            fixed = end - size;
            fits = true;
            break;
          }
          end = it->first;
        }
        if (!fits && end >= 0x10000 + size) {
          fixed = end - size;
          fits = true;
        }
        if (!fits)
          return done(0);
      }
      auto result = allocate(b, fixed);
      return done(result ? *result : 0);
    }
    if (ordinal == 5) {
      if (a == file_records || a == callback_stack)
        return done(UINT32_MAX);
      // Module images and live thread stacks are not ordinary allocations.
      for (const auto &[id, module] : modules)
        if (a == module.allocation)
          return done(UINT32_MAX);
      for (const auto &[id, thread] : threads)
        if (a == thread.stack)
          return done(UINT32_MAX);
      return done(allocations.erase(a) ? 0 : UINT32_MAX);
    }
    if (ordinal >= 6 && ordinal <= 8) {
      unsigned total = 0, largest = 0, end = 0x10000;
      for (auto [at, size] : allocations) {
        total += at - end;
        largest = std::max(largest, at - end);
        end = at + size;
      }
      total += ram.size() - end;
      largest = std::max(largest, static_cast<unsigned>(ram.size() - end));
      return done(ordinal == 6 ? ram.size() : ordinal == 7 ? largest : total);
    }
    return unsupported();
  }
  if (gate.library == "loadcore") {
    if (ordinal == 3)
      return done(iop_loadcore_internals);
    if (ordinal == 12)
      return done(0); // This HLE startup installs no boot-mode records.
    if (ordinal == 11) {
      auto descriptor = memory(a, 20);
      if (!descriptor || (a & 3))
        return unsupported();
      std::string name;
      for (unsigned n = 12; n < 20 && (*descriptor)[n] != std::byte{}; ++n)
        name += static_cast<char>((*descriptor)[n]);
      const auto version = iop_get(*descriptor, 8) & 0xffff;
      const auto library = libraries.find(name);
      if (library == libraries.end())
        return done(0);
      // SDK hooks temporarily change the published version in guest RAM.
      const auto current_version =
          iop_get(ram, library->second.table.address + 8) & 0xffff;
      if ((current_version >> 8) != (version >> 8) || current_version < version)
        return done(0);
      return done(library->second.table.address + 20);
    }
    if (ordinal == 4 || ordinal == 5)
      return done(); // coherent I/D cache profile
    if (ordinal == 6 || ordinal == 10) {
      auto &module = modules.at(gate.module);
      for (const auto &library : module.installed.exports)
        if (library.address == a) {
          if (libraries.contains(library.name))
            return done(UINT32_MAX);
          auto table = library;
          table.version = iop_get(ram, a + 8) & 0xffff;
          libraries.emplace(library.name,
                            Library{gate.module, std::move(table)});
          sync_loadcore();
          return done();
        }
      return done(UINT32_MAX);
    }
    if (ordinal == 7) {
      for (auto it = libraries.begin(); it != libraries.end(); ++it)
        if (it->second.table.address == a) {
          libraries.erase(it);
          sync_loadcore();
          return done();
        }
      return done(UINT32_MAX);
    }
    return unsupported();
  }
  if (gate.library == "thbase") {
    if (ordinal == 4) {
      auto descriptor = memory(a, 20);
      if (!descriptor)
        return failure(descriptor.error());
      auto result =
          create_thread(gate.module, iop_get(*descriptor, 8),
                        iop_get(*descriptor, 12), iop_get(*descriptor, 16));
      if (result) {
        threads.at(*result).attributes = iop_get(*descriptor);
        threads.at(*result).option = iop_get(*descriptor, 4);
      }
      return done(result ? *result : UINT32_MAX);
    }
    if (ordinal == 5) {
      auto target = threads.find(a);
      if (target == threads.end() || target->second.wait != Wait::dormant ||
          a == t.id)
        return done(UINT32_MAX);
      allocations.erase(target->second.stack);
      set_wait(target->second, Wait::dormant);
      threads.erase(target);
      return done();
    }
    if (ordinal == 6) {
      auto target = threads.find(a);
      if (target == threads.end() || target->second.wait != Wait::dormant)
        return done(UINT32_MAX);
      auto &thread = target->second;
      thread.cpu = {};
      thread.cpu.pc = thread.entry;
      thread.cpu.gpr[4] = b;
      thread.cpu.gpr[28] = modules.at(thread.module).info.gp;
      thread.cpu.gpr[29] = thread.stack + thread.stack_bytes - 16;
      thread.cpu.gpr[31] = 0xfffffff0;
      if (auto ready = make_ready(thread); !ready)
        return ready;
      return done();
    }
    if (ordinal == 8) {
      set_wait(t, Wait::dormant);
      return done();
    }
    if (ordinal == 20)
      return done(t.id, 32);
    if (ordinal == 22 || ordinal == 23) {
      const auto target = threads.find(a ? a : t.id);
      if (target == threads.end())
        return done(UINT32_MAX);
      auto out = memory(b, iop_thread_info_bytes);
      if (!out || (b & 3))
        return unsupported();
      const auto &thread = target->second;
      const auto status = thread.wait == Wait::dormant ? 16u
                          : thread.wait != Wait::ready ? 4u
                          : thread.id == t.id          ? 1u
                                                       : 2u;
      const auto wait_type = thread.wait == Wait::sleep       ? 1u
                             : thread.wait == Wait::delay     ? 2u
                             : thread.wait == Wait::semaphore ? 3u
                             : thread.wait == Wait::event     ? 4u
                                                              : 0u;
      std::fill(out->begin(), out->end(), std::byte{});
      const std::array<unsigned, 12> fields{thread.attributes,
                                            thread.option,
                                            status,
                                            thread.entry,
                                            thread.stack,
                                            thread.stack_bytes,
                                            thread.cpu.gpr[28],
                                            thread.initial_priority,
                                            thread.priority,
                                            wait_type,
                                            thread.wait_id,
                                            thread.wakeups};
      for (unsigned n = 0; n < fields.size(); ++n)
        iop_put(*out, n * 4, fields[n]);
      return done();
    }
    if (ordinal == 24) {
      if (t.wakeups)
        --t.wakeups;
      else
        set_wait(t, Wait::sleep);
      return done();
    }
    if (ordinal == 25 || ordinal == 26) {
      auto target = threads.find(a);
      if (target == threads.end() || target->second.wait == Wait::dormant)
        return done(UINT32_MAX);
      if (target->second.wait == Wait::sleep) {
        if (auto ready = make_ready(target->second); !ready)
          return ready;
      } else
        ++target->second.wakeups;
      return done();
    }
    if (ordinal == 14 || ordinal == 15) {
      auto target = threads.find(a ? a : t.id);
      if (target == threads.end() || b < 1 || b > 126)
        return done(UINT32_MAX);
      target->second.priority = b;
      if (target->second.wait == Wait::ready) {
        if (auto ready = make_ready(target->second); !ready)
          return ready;
      }
      return done();
    }
    if (ordinal == 33) {
      const auto delay = (std::uint64_t(a) * 36864000 + 999999) / 1000000;
      if (delay > UINT64_MAX - ticks)
        return failure(iop_error("IOP delay overflow"));
      t.wake_tick = ticks + delay;
      set_wait(t, Wait::delay);
      return done();
    }
    if (ordinal == 34) {
      auto output = memory(a, 8);
      if (!output)
        return failure(output.error());
      iop_put(*output, 0, ticks);
      iop_put(*output, 4, ticks >> 32);
      return done();
    }
    if (ordinal == 35 || ordinal == 36) {
      auto clock = memory(a, 8);
      if (!clock || (a & 3) || !b || (b & 3) || !memory(b, 4))
        return unsupported();
      const auto delay = std::uint64_t(iop_get(*clock)) |
                         (std::uint64_t(iop_get(*clock, 4)) << 32);
      const auto pc = b >= 0x80000000 && b < 0xc0000000 ? b & 0x1fffffff : b;
      std::uint32_t owner{};
      for (const auto &[id, module] : modules)
        for (const auto &segment : module.image.segments)
          if ((segment.flags & 4) && pc >= module.info.base + segment.address &&
              std::uint64_t(pc - module.info.base - segment.address) + 4 <=
                  segment.bytes.size())
            owner = id;
      if (!owner)
        return unsupported();
      const auto free = std::find_if(alarms.begin(), alarms.end(),
                                     [](const auto &slot) { return !slot; });
      if (free == alarms.end() || next_alarm_generation == UINT64_MAX ||
          delay > UINT64_MAX - ticks)
        return done(UINT32_MAX);
      *free = Alarm{VblankHandler{0, 0, b, c, owner, ++next_alarm_generation,
                                  ticks + delay, CallbackKind::alarm},
                    false};
      ++alarm_count;
      return done(0);
    }
    if (ordinal == 37 || ordinal == 38) {
      const auto found =
          std::find_if(alarms.begin(), alarms.end(), [&](const auto &slot) {
            return slot && slot->handler.entry == a &&
                   slot->handler.argument == b;
          });
      if (found == alarms.end())
        return done(std::uint32_t(-105));
      const auto generation = (*found)->handler.generation;
      std::erase_if(callbacks, [&](const auto &event) {
        return event.kind == CallbackKind::alarm &&
               event.generation == generation;
      });
      found->reset();
      --alarm_count;
      return done(0);
    }
    if (ordinal == 39) {
      if (!b)
        return done(t.cpu.gpr[2]);
      auto output = memory(b, 8);
      if (!output || (b & 3))
        return unsupported();
      const auto clock = std::uint64_t(a) * 36864000 / 1000000;
      iop_put(*output, 0, clock);
      iop_put(*output, 4, clock >> 32);
      return done(t.cpu.gpr[2]); // Conversion is pure; it advances no time.
    }
    if (ordinal == 40) {
      if (!a)
        return done(t.cpu.gpr[2]);
      auto input = memory(a, 8);
      auto seconds = b ? memory(b, 4)
                       : Result<std::span<std::byte>>(std::span<std::byte>{});
      auto fraction = c ? memory(c, 4)
                        : Result<std::span<std::byte>>(std::span<std::byte>{});
      if (!input || !seconds || !fraction || ((a | b | c) & 3))
        return unsupported();
      const auto clock = std::uint64_t(iop_get(*input)) |
                         (std::uint64_t(iop_get(*input, 4)) << 32);
      const auto usec = std::uint64_t(static_cast<unsigned __int128>(clock) *
                                      1000000 / 36864000);
      if (b)
        iop_put(*seconds, 0, usec / 1000000);
      if (c)
        iop_put(*fraction, 0, usec % 1000000);
      return done(t.cpu.gpr[2]);
    }
    return unsupported();
  }
  if (gate.library == "thsemap") {
    if (ordinal == 4) {
      auto descriptor = memory(a, 16);
      if (!descriptor)
        return failure(descriptor.error());
      const auto count = iop_get(*descriptor, 8),
                 max = iop_get(*descriptor, 12);
      if (iop_get(*descriptor) || !max || count > max || max > INT32_MAX)
        return done(UINT32_MAX);
      const auto id = next_sema++;
      semaphores.emplace(id, Sema{count, max, {}});
      return done(id);
    }
    auto found = semaphores.find(a);
    if (found == semaphores.end())
      return done(UINT32_MAX);
    auto &sema = found->second;
    if (ordinal == 5) {
      for (auto id : sema.waiting) {
        if (auto ready = make_ready(threads.at(id)); !ready)
          return ready;
        threads.at(id).cpu.gpr[2] = UINT32_MAX;
      }
      semaphores.erase(found);
      return done();
    }
    if (ordinal == 6 || ordinal == 7) {
      if (!sema.waiting.empty()) {
        if (auto ready = make_ready(threads.at(sema.waiting.front())); !ready)
          return ready;
        sema.waiting.pop_front();
      } else if (sema.count < sema.max) {
        ++sema.count;
        return done(0, ordinal == 6 && !t.callback ? 70 : 1);
      } else
        return done(UINT32_MAX, ordinal == 6 && !t.callback ? 70 : 1);
      return done();
    }
    if (ordinal == 8 || ordinal == 9) {
      if (sema.count) {
        --sema.count;
        return done(0, !t.callback ? (ordinal == 8 ? 88 : 63) : 1);
      } else if (ordinal == 9)
        return done(UINT32_MAX, !t.callback ? 64 : 1);
      else {
        sema.waiting.push_back(t.id);
        set_wait(t, Wait::semaphore);
        t.wait_id = a;
      }
      return done();
    }
    return unsupported();
  }
  if (gate.library == "sifcmd") {
    if (ordinal == 14 || ordinal == 4)
      return done();
    if (ordinal == 19) {
      auto record = memory(a, 24);
      if (!record || !threads.contains(b))
        return failure(iop_error("Invalid IOP RPC queue"));
      queues[a] = b;
      std::fill(record->begin(), record->end(), std::byte{});
      iop_put(*record, 0, b);
      return done();
    }
    if (ordinal == 17) {
      auto record = memory(a, 80);
      auto stack = memory(t.cpu.gpr[29] + 16, 12);
      if (!record || !stack || !memory(c, 4) || !memory(d, 16))
        return failure(iop_error("Invalid IOP RPC server arguments"));
      const auto queue = iop_get(*stack, 8);
      if (iop_get(*stack) || iop_get(*stack, 4))
        return unsupported();
      if (!queues.contains(queue) || servers.contains(a))
        return done(UINT32_MAX);
      // Stable std::map nodes keep subscription owner pointers valid.
      auto [it, inserted] = servers.emplace(a, Server{});
      auto &server = it->second;
      server.runtime = this;
      server.record = a;
      server.function = c;
      server.buffer = d;
      server.queue = queue;
      server.thread = queues.at(queue);
      server.subscription = registry.subscribe(b, &server, rpc);
      std::fill(record->begin(), record->end(), std::byte{});
      for (auto [offset, value] :
           {std::pair{0u, b}, {4u, c}, {8u, d}, {64u, queue}})
        iop_put(*record, offset, value);
      // The active bit is owner bookkeeping; do not extend the SDK record.
      return done();
    }
    if (ordinal == 22) {
      for (auto &[id, server] : servers)
        if (server.queue == a && server.thread == t.id) {
          set_wait(t, Wait::rpc);
          t.wait_id = id;
          t.rpc_continuation = t.cpu.pc;
          return {};
        }
      return failure(iop_error("RPC loop has no registered server"));
    }
    if (ordinal == 24) {
      auto found = servers.find(a);
      if (found == servers.end())
        return done(0);
      if (!found->second.requests.empty() ||
          (threads.contains(found->second.thread) &&
           threads.at(found->second.thread).rpc))
        return failure(
            iop_error("Cannot remove an RPC server with accepted requests"));
      registry.unsubscribe(found->second.subscription);
      servers.erase(found);
      return done(a);
    }
    if (ordinal == 25) {
      for (const auto &[id, server] : servers)
        if (server.queue == a)
          return done(UINT32_MAX);
      return done(queues.erase(a) ? a : 0);
    }
    return unsupported();
  }
  if (gate.library == "intrman") {
    if (ordinal == 4) {
      if ((a >= 32 && a != 36 && a != 40 && a != 44 && a != 45) || b > 3 ||
          !c || (c & 3) || !memory(c, 4))
        return done(UINT32_MAX);
      if (next_interrupt_generation == UINT64_MAX)
        return done(UINT32_MAX);
      const auto pc = c >= 0x80000000 && c < 0xc0000000 ? c & 0x1fffffff : c;
      std::uint32_t owner{};
      for (const auto &[id, module] : modules)
        for (const auto &segment : module.image.segments)
          if ((segment.flags & 4) && pc >= module.info.base + segment.address &&
              std::uint64_t(pc - module.info.base - segment.address) + 4 <=
                  segment.bytes.size())
            owner = id;
      if (!owner)
        return done(UINT32_MAX);
      const auto [it, inserted] = interrupt_handlers.emplace(
          a, InterruptHandler{owner, c, d, b, next_interrupt_generation + 1});
      if (inserted)
        ++next_interrupt_generation;
      return done(inserted ? 0 : UINT32_MAX);
    }
    if (ordinal == 5)
      return done(interrupt_handlers.erase(a) ? 0 : UINT32_MAX);
    if (ordinal == 6 || ordinal == 7) {
      if (a >= 32 && a != 36 && a != 40 && a != 44 && a != 45)
        return done(UINT32_MAX);
      if (ordinal == 7 && b) {
        auto out = memory(b, 4);
        if (!out || (b & 3))
          return unsupported();
        iop_put(*out, 0, bool(interrupt_mask & (UINT64_C(1) << a)));
      }
      if (ordinal == 6)
        interrupt_mask |= UINT64_C(1) << a;
      else
        interrupt_mask &= ~(UINT64_C(1) << a);
      if (a >= 32)
        hardware.enable_dma_interrupt(a, ordinal == 6);
      return done();
    }
    if (ordinal == 8) {
      const auto was = interrupts_enabled;
      interrupts_enabled = false;
      return done(was ? 0 : UINT32_MAX);
    }
    if (ordinal == 9) {
      interrupts_enabled = true;
      return done();
    }
    if (ordinal == 17) {
      auto out = memory(a, 4);
      if (!out || (a & 3))
        return unsupported();
      const auto charge = interrupts_enabled ? 12 : 13;
      iop_put(*out, 0, interrupts_enabled);
      interrupts_enabled = false;
      return done(0, charge);
    }
    if (ordinal == 18) {
      if (a > 1)
        return unsupported();
      interrupts_enabled = a;
      return done(0, 7);
    }
    if (ordinal == 23)
      return done(0);
    return unsupported();
  }
  if (gate.library == "dmacman" && ordinal == 28) {
    const auto stack = std::uint64_t(t.cpu.gpr[29]) + 16;
    if (stack > UINT32_MAX)
      return unsupported();
    auto direction = memory(stack, 4);
    if (!direction)
      return unsupported();
    return done(hardware.configure_slice(a, b, c, d, iop_get(*direction)));
  }
  if (gate.library == "dmacman" && ordinal == 32) {
    const auto status = hardware.start_dma(a, ticks);
    return status ? unsupported() : done(t.cpu.gpr[2]); // SDK void entrypoint.
  }
  if (gate.library == "dmacman" && ordinal >= 33 && ordinal <= 35) {
    if (a >= hardware.dma_configuration.size() || (ordinal == 33 && b > 7))
      return done(UINT32_MAX);
    auto &config = hardware.dma_configuration[a];
    if (ordinal == 33)
      config = (config & 8) | b;
    else if (ordinal == 34)
      config |= 8;
    else
      config &= ~8u;
    return done();
  }
  if (gate.library == "thevent") {
    if (ordinal == 4) {
      auto descriptor = memory(a, 12);
      if (!descriptor || (a & 3))
        return unsupported();
      const auto attr = iop_get(*descriptor);
      if (attr & ~2u)
        return done(UINT32_MAX);
      const auto id = next_event++;
      events.emplace(id, Event{iop_get(*descriptor, 8), attr, {}});
      return done(id);
    }
    auto found = events.find(a);
    if (found == events.end())
      return done(UINT32_MAX);
    auto &event = found->second;
    auto satisfied = [&](const Thread &target) {
      return target.wait_mode & 1
                 ? bool(event.bits & target.wait_bits)
                 : (event.bits & target.wait_bits) == target.wait_bits;
    };
    auto release = [&](Thread &target) -> Result<void> {
      if (target.wait_output) {
        auto out = memory(target.wait_output, 4);
        if (!out)
          return failure(out.error());
        iop_put(*out, 0, event.bits);
      }
      if (target.wait_mode & 16)
        event.bits = 0;
      if (auto ready = make_ready(target); !ready)
        return ready;
      target.cpu.gpr[2] = 0;
      return {};
    };
    if (ordinal == 5) {
      for (auto id : event.waiting) {
        if (auto ready = make_ready(threads.at(id)); !ready)
          return ready;
        threads.at(id).cpu.gpr[2] = UINT32_MAX;
      }
      events.erase(found);
      return done();
    }
    if (ordinal == 6 || ordinal == 7) {
      event.bits |= b;
      for (auto it = event.waiting.begin(); it != event.waiting.end();) {
        auto &target = threads.at(*it);
        if (!satisfied(target)) {
          ++it;
          continue;
        }
        auto released = release(target);
        if (!released)
          return released;
        it = event.waiting.erase(it);
      }
      return done();
    }
    if (ordinal == 8 || ordinal == 9) {
      event.bits &= b;
      return done();
    }
    if (ordinal == 10 || ordinal == 11) {
      if (!b || (c & ~17u) || (d && ((d & 3) || !memory(d, 4))))
        return done(UINT32_MAX);
      if (!(event.attr & 2) && !event.waiting.empty())
        return done(UINT32_MAX);
      t.wait_bits = b;
      t.wait_mode = c;
      t.wait_output = d;
      if (satisfied(t)) {
        auto released = release(t);
        if (!released)
          return released;
        return done();
      }
      if (ordinal == 11)
        return done(UINT32_MAX);
      event.waiting.push_back(t.id);
      set_wait(t, Wait::event);
      t.wait_id = a;
      return done();
    }
    return unsupported();
  }
  if (gate.library == "sysclib") {
    if (ordinal == 20) {
      auto destination = string(a), source = string(b);
      if (!destination || !source || destination->size() > UINT32_MAX - a)
        return unsupported();
      auto output = memory(a + destination->size(), source->size() + 1);
      if (!output)
        return failure(output.error());
      std::memcpy(output->data(), source->c_str(), source->size() + 1);
      return done(a);
    }
    if (ordinal == 30) {
      auto output = memory(a, c);
      if (!output)
        return failure(output.error());
      std::vector<std::byte> copy(c);
      for (unsigned n = 0; n < c; ++n) {
        if (n > UINT32_MAX - b)
          return unsupported();
        auto byte = memory(b + n, 1);
        if (!byte)
          return failure(byte.error());
        copy[n] = (*byte)[0];
        if (copy[n] == std::byte{})
          break;
      }
      std::copy(copy.begin(), copy.end(), output->begin());
      return done(a);
    }
    if (ordinal == 29 || ordinal == 15 || ordinal == 11) {
      for (unsigned n = 0; n < c; ++n) {
        if (n > UINT32_MAX - a || n > UINT32_MAX - b)
          return unsupported();
        auto left = memory(a + n, 1), right = memory(b + n, 1);
        if (!left || !right)
          return unsupported();
        const auto l = std::to_integer<unsigned>((*left)[0]);
        const auto r = std::to_integer<unsigned>((*right)[0]);
        if (l != r)
          return done(static_cast<unsigned>(static_cast<int>(l) - r));
        if (ordinal == 29 && !l)
          break;
      }
      return done();
    }
    if (ordinal == 21 || ordinal == 25 || ordinal == 26 || ordinal == 32) {
      auto text = string(a);
      if (!text)
        return failure(text.error());
      const char needle = static_cast<char>(b);
      const auto at = needle == '\0'                   ? text->size()
                      : ordinal == 26 || ordinal == 32 ? text->rfind(needle)
                                                       : text->find(needle);
      return done(at == std::string::npos ? 0 : a + at);
    }
    if (ordinal == 12 || ordinal == 13 || ordinal == 14 || ordinal == 16 ||
        ordinal == 17) {
      auto count = ordinal == 17 ? b : c;
      const auto dst = ordinal == 16 ? b : a, src = ordinal == 16 ? a : b;
      auto output = memory(dst, count);
      if (!output)
        return failure(output.error());
      if (ordinal == 14 || ordinal == 17)
        std::fill(output->begin(), output->end(),
                  std::byte(ordinal == 14 ? b : 0));
      else {
        auto input = memory(src, count);
        if (!input)
          return failure(input.error());
        std::memmove(output->data(), input->data(), count);
      }
      return done(a, ordinal == 12   ? iop_kernel_cycles::copy(dst, src, count)
                     : ordinal == 13 ? iop_kernel_cycles::move(dst, src, count)
                     : ordinal == 14 ? iop_kernel_cycles::fill(dst, b, count)
                     : ordinal == 16 && dst
                         ? iop_kernel_cycles::move(dst, src, count) + 10
                     : ordinal == 17 && dst
                         ? iop_kernel_cycles::fill(dst, 0, count) + 9
                         : 1);
    }
    if (ordinal == 27) {
      auto text = string(a);
      if (!text)
        return failure(text.error());
      return done(text->size());
    }
    if (ordinal == 22 || ordinal == 23) {
      auto text = string(b);
      if (!text)
        return failure(text.error());
      if (ordinal == 23) {
        auto output = memory(a, text->size() + 1);
        if (!output)
          return failure(output.error());
        std::memcpy(output->data(), text->c_str(), text->size() + 1);
        return done(a);
      }
      auto left = string(a);
      if (!left)
        return failure(left.error());
      return done(static_cast<std::uint32_t>(left->compare(*text)));
    }
    return unsupported();
  }
  return unsupported();
}
Result<void> IopRuntime::Impl::resume_cdvd_stream() {
  auto *thread = cdvd_stream_head;
  while (thread) {
    auto *next = thread->schedule_next;
    auto &read = *thread->stream_read;
    const bool revoked = read.generation != drive->generation();
    if (!revoked && !drive->error && !drive->stream_stat())
      break;
    if (!revoked && !drive->error) {
      auto bytes = drive->stream_read(read.sectors - read.done, ticks);
      if (!bytes)
        return failure(bytes.error());
      auto target = memory(read.address + read.done * 2048, bytes->size());
      if (!target)
        return failure(target.error());
      std::copy(bytes->begin(), bytes->end(), target->begin());
      read.done += bytes->size() / 2048;
    }
    if (revoked || drive->error || read.done == read.sectors) {
      if (read.error_address) {
        auto result = memory(read.error_address, 4);
        if (!result)
          return failure(result.error());
        iop_put(*result, 0, revoked ? 0x13 : drive->error);
      }
      thread->cpu.gpr[2] = read.done;
      thread->stream_read.reset();
      if (auto ready = make_ready(*thread); !ready)
        return ready;
    }
    thread = next;
  }
  return {};
}
} // namespace reemotion::runtime
