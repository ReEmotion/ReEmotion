#include "iop_sif_state.hpp"
#include <cstring>
#include <limits>

namespace reemotion::runtime {
namespace {
RpcReply scalar(std::int32_t value) {
  RpcReply reply;
  reply.result.resize(4);
  iop_put(reply.result, 0, value);
  return reply;
}
bool valid_output(unsigned address, std::size_t bytes) {
  address = IopSifPeer::Impl::ee_address(address);
  return address <= 0x02000000 && bytes <= 0x02000000 - address;
}
Result<unsigned> extent(std::span<const std::byte> ram) {
  if (ram.size() < 52 || std::memcmp(ram.data(), "\177ELF\1\1\1", 7))
    return failure(iop_error("Invalid IRX buffer header"));
  const auto table = iop_get(ram, 32), count = iop_get(ram, 48) & 0xffff;
  if (count > 4096 || table > ram.size() || count * 40 > ram.size() - table)
    return failure(iop_error("Invalid IRX buffer section table"));
  unsigned end = table + count * 40;
  for (unsigned n = 1; n < count; ++n) {
    const auto at = table + n * 40;
    if (iop_get(ram, at + 4) == 8)
      continue;
    const auto offset = iop_get(ram, at + 16), bytes = iop_get(ram, at + 20);
    if (offset > ram.size() || bytes > ram.size() - offset)
      return failure(iop_error("IRX buffer section exceeds IOP RAM"));
    end = std::max(end, offset + bytes);
  }
  return end;
}
} // namespace
Result<RpcReply> IopSifPeer::Impl::fileio(const RpcRequest &request) {
  const auto bytes = std::span(request.arguments);
  if (boot_info.image_version >= 2200)
    return fileio_extended(request);
  if (request.method == 255) {
    RpcReply reply;
    if (request.receive_size != 4 && request.receive_size != 8)
      return failure(iop_error("Unsupported FileIO version buffer size"));
    const char *version = request.receive_size >= 8 ? "1000...." : "1000";
    reply.result.assign(reinterpret_cast<const std::byte *>(version),
                        reinterpret_cast<const std::byte *>(version) +
                            request.receive_size);
    return reply;
  }
  if (request.receive_size < 4)
    return failure(iop_error("FileIO requires a result word"));
  const auto need = [&](unsigned n) { return bytes.size() >= n; };
  switch (request.method) {
  case 0: {
    if (!need(5))
      break;
    auto path = text(bytes, 4);
    if (!path)
      return failure(path.error());
    return scalar(files.open(*path, iop_get(bytes)));
  }
  case 1:
  case 10:
    if (!need(4))
      break;
    return scalar(files.close(iop_get(bytes)));
  case 2: {
    if (!need(16) || !valid_output(iop_get(bytes, 4), iop_get(bytes, 8)) ||
        !valid_output(iop_get(bytes, 12), 48))
      break;
    auto data = files.read(iop_get(bytes), iop_get(bytes, 8));
    auto reply = scalar(data.result);
    if (data.result >= 0) {
      reply.writes.push_back({iop_get(bytes, 4), std::move(data.bytes)});
      if (iop_get(bytes, 12))
        reply.writes.push_back(
            {iop_get(bytes, 12), std::vector<std::byte>(48)});
    }
    return reply;
  }
  case 3: {
    if (!need(32))
      break;
    const auto size = iop_get(bytes, 8), mis = iop_get(bytes, 12);
    if (mis > 16 || mis > size || size > 1024 * 1024)
      break;
    std::vector<std::byte> data(bytes.begin() + 16, bytes.begin() + 16 + mis);
    auto rest = port->capture_ee(iop_get(bytes, 4) + mis, size - mis);
    if (!rest)
      return failure(rest.error());
    data.insert(data.end(), rest->begin(), rest->end());
    return scalar(files.write(iop_get(bytes), data));
  }
  case 4:
    if (!need(12))
      break;
    return scalar(files.seek(iop_get(bytes),
                             static_cast<std::int32_t>(iop_get(bytes, 4)),
                             iop_get(bytes, 8)));
  case 6:
  case 7:
  case 8:
  case 9: {
    auto path = text(bytes, 0);
    if (!path)
      return failure(path.error());
    const auto result = request.method == 7 ? files.mkdir(*path)
                        : request.method == 9
                            ? files.dopen(*path)
                            : files.remove(*path, request.method == 8);
    return scalar(result);
  }
  case 11: {
    if (!need(8) || !valid_output(iop_get(bytes, 4), 300))
      break;
    auto entry = files.dread(iop_get(bytes));
    auto reply = scalar(entry.result);
    if (entry.result > 0)
      reply.writes.push_back({iop_get(bytes, 4), std::move(entry.bytes)});
    return reply;
  }
  case 12: {
    if (!need(5) || !valid_output(iop_get(bytes), 40))
      break;
    auto path = text(bytes, 4);
    if (!path)
      return failure(path.error());
    auto stat = files.stat(*path);
    auto reply = scalar(stat.result);
    if (!stat.result)
      reply.writes.push_back({iop_get(bytes), std::move(stat.bytes)});
    return reply;
  }
  default:
    return failure(iop_error("Unsupported FileIO method " +
                             std::to_string(request.method)));
  }
  return failure(iop_error("Malformed FileIO request"));
}
Result<RpcReply> IopSifPeer::Impl::filexio(const RpcRequest &request) {
  const auto bytes = std::span(request.arguments);
  if (request.receive_size < 4)
    return failure(iop_error("FileXio requires a result word"));
  switch (request.method) {
  case 9: {
    if (bytes.size() < 520)
      break;
    auto path = text(bytes.first(512), 0);
    if (!path)
      return failure(path.error());
    return scalar(files.open(*path, iop_get(bytes, 512), iop_get(bytes, 516)));
  }
  case 10:
  case 3:
    if (bytes.size() < 4)
      break;
    return scalar(files.close(iop_get(bytes)));
  case 11: {
    if (bytes.size() < 16 ||
        !valid_output(iop_get(bytes, 4), iop_get(bytes, 8)) ||
        !valid_output(iop_get(bytes, 12), 144))
      break;
    auto data = files.read(iop_get(bytes), iop_get(bytes, 8));
    auto reply = scalar(data.result);
    if (data.result >= 0) {
      reply.writes.push_back({iop_get(bytes, 4), std::move(data.bytes)});
      if (iop_get(bytes, 12))
        reply.writes.push_back(
            {iop_get(bytes, 12), std::vector<std::byte>(144)});
    }
    return reply;
  }
  case 12: {
    if (bytes.size() < 80)
      break;
    const auto size = iop_get(bytes, 8), mis = iop_get(bytes, 12);
    if (mis > 64 || mis > size || size > 1024 * 1024)
      break;
    std::vector<std::byte> data(bytes.begin() + 16, bytes.begin() + 16 + mis);
    auto rest = port->capture_ee(iop_get(bytes, 4) + mis, size - mis);
    if (!rest)
      return failure(rest.error());
    data.insert(data.end(), rest->begin(), rest->end());
    return scalar(files.write(iop_get(bytes), data));
  }
  case 13:
    if (bytes.size() < 12)
      break;
    return scalar(files.seek(iop_get(bytes),
                             static_cast<std::int32_t>(iop_get(bytes, 4)),
                             iop_get(bytes, 8)));
  case 1:
  case 15:
  case 30:
  case 29: {
    if (bytes.size() < (request.method == 29 ? 516u : 512u))
      break;
    auto path = text(bytes.first(512), 0);
    if (!path)
      return failure(path.error());
    return scalar(request.method == 1 ? files.dopen(*path)
                  : request.method == 29
                      ? files.mkdir(*path, iop_get(bytes, 512))
                      : files.remove(*path, request.method == 15));
  }
  case 2: {
    if (bytes.size() < 8 || !valid_output(iop_get(bytes, 4), 324))
      break;
    auto entry = files.dread(iop_get(bytes), true);
    auto reply = scalar(entry.result);
    if (entry.result > 0)
      reply.writes.push_back({iop_get(bytes, 4), std::move(entry.bytes)});
    return reply;
  }
  case 16: {
    if (bytes.size() < 516 || !valid_output(iop_get(bytes, 512), 64))
      break;
    auto path = text(bytes.first(512), 0);
    if (!path)
      return failure(path.error());
    auto stat = files.stat(*path, true);
    auto reply = scalar(stat.result);
    if (!stat.result)
      reply.writes.push_back({iop_get(bytes, 512), std::move(stat.bytes)});
    return reply;
  }
  case 4:
  case 5:
  case 18:
  case 24: // no disk, formatter or hardware device bound
    return scalar(-19);
  default:
    return failure(iop_error("Unsupported PS2SDK FileXio method " +
                             std::to_string(request.method)));
  }
  return failure(iop_error("Malformed PS2SDK FileXio request"));
}
Result<RpcReply> IopSifPeer::Impl::heap(const RpcRequest &request) {
  const auto bytes = std::span(request.arguments);
  if (request.receive_size < 4 || bytes.size() < 4)
    return failure(iop_error("Malformed SIF heap request"));
  if (request.method == 1 || request.method == 4) {
    if (request.method == 4 && bytes.size() < 12)
      return failure(iop_error("Malformed fixed SIF allocation"));
    auto allocated = iop->allocate(
        request.method == 1 ? iop_get(bytes) : iop_get(bytes, 4),
        request.method == 4 && iop_get(bytes) == 2 ? iop_get(bytes, 8) : 0);
    return scalar(allocated ? *allocated : 0);
  }
  if (request.method == 2)
    return scalar(iop->release(iop_get(bytes)) ? 0 : -1);
  if (request.method == 3) {
    auto path = text(bytes, 4);
    if (!path)
      return failure(path.error());
    const auto fd = files.open(*path, 1);
    if (fd < 0)
      return scalar(fd);
    auto content = files.read(fd, 1024 * 1024);
    files.close(fd);
    if (content.result < 0)
      return scalar(content.result);
    auto target = iop->memory(iop_get(bytes), content.bytes.size());
    if (!target)
      return scalar(-22);
    std::copy(content.bytes.begin(), content.bytes.end(), target->begin());
    return scalar(content.result);
  }
  if (request.method == 5)
    return scalar(iop::ram_bytes);
  return failure(iop_error("Unsupported SIF heap method"));
}
Result<RpcReply> IopSifPeer::Impl::device(std::uint32_t service,
                                          const RpcRequest &request) {
  if ((service >= 0x80000592 && service <= 0x8000059c) &&
      !(service == 0x80000593 && request.method == 1))
    return cdvd(service, request);
  // Optical media uses the shared drive above. Card and pad still return
  // explicit unavailable results; RTC is independent of inserted media.
  if (request.receive_size > 4096)
    return failure(iop_error("Device RPC reply exceeds the control limit"));
  RpcReply reply;
  reply.result.resize(request.receive_size);
  auto word = [&](unsigned at, unsigned value) {
    if (at + 4 <= reply.result.size())
      iop_put(reply.result, at, value);
  };
  if (service == 0x09090900 && request.method == 2) {
    if ((!request.arguments.empty() && request.arguments.size() < 4) ||
        request.receive_size < 4)
      return failure(iop_error("Malformed power-button control request"));
    // The explicit HLE service owns this mode. It does not fabricate a button
    // event, claim that a failed guest module loaded, or power off the host.
    poweroff_auto = !request.arguments.empty() && iop_get(request.arguments);
    word(0, 1);
    return reply;
  }
  if (service == 0x80000593) {
    if (request.receive_size < 4)
      return failure(iop_error("Missing CDVD result"));
    switch (request.method) {
    case 1: { // RTC is independent of whether an optical disk is inserted.
      if (request.receive_size < 12)
        return failure(iop_error("Missing CDVD clock record"));
      std::array<std::byte, 8> clock{};
      if (!read_cdvd_clock(clock)) {
        word(4, 0x80);
        return reply;
      }
      word(0, 1);
      std::copy(clock.begin(), clock.end(), reply.result.begin() + 4);
      return reply;
    }
    default:
      break;
    }
  }
  if ((service & 0xffffff00u) == 0x80000100 && request.method == 1 &&
      request.arguments.size() >= 4 && request.receive_size >= 16) {
    const auto command = iop_get(request.arguments);
    if (command == 0x12)
      word(12, 0x100); // declared HLE protocol version
    else if (command == 0x10)
      word(12, 1); // initialize service, no pad attached
    else if (command != 1 && command != 8 && command != 0x80000100 &&
             command != 0x80000105 && command != 0x8000010d)
      return failure(iop_error("Unsupported PAD control method"));
    return reply; // opening/configuring an absent pad fails
  }
  if (service == 0x80000400) {
    word(0, static_cast<unsigned>(-1));
    return reply; // no card image bound; never create/format an image
  }
  return failure(iop_error("Unsupported device RPC control method"));
}
Result<RpcReply> IopSifPeer::Impl::loadfile(const RpcRequest &request) {
  const auto bytes = std::span(request.arguments);
  if (request.receive_size < 4)
    return failure(iop_error("LOADFILE requires a result word"));
  if (request.method == 255) {
    if (!bytes.empty() || request.receive_size != 4)
      return failure(iop_error("Invalid LOADFILE version query"));
    // The SDK compares four ASCII bytes, not an IRX BCD module version.
    // Report the validated reset image's generation; the default HLE profile
    // uses Play!'s unspecified-version marker rather than claiming an image.
    if (!boot_info.image_version)
      return scalar(0x2e2e2e2e); // "...."
    RpcReply reply;
    reply.result.resize(4);
    auto version = boot_info.image_version;
    for (unsigned i = 4; i != 0; --i) {
      reply.result[i - 1] = std::byte('0' + version % 10);
      version /= 10;
    }
    return reply;
  }
  if (request.method == 8) {
    if (bytes.size() < 4)
      return failure(iop_error("Missing module ID"));
    auto unloaded = iop->unload(iop_get(bytes));
    return scalar(unloaded ? 0 : -1);
  }
  if (request.method == 7) {
    if (bytes.size() < 4)
      return failure(iop_error("Missing module ID"));
    auto stopped = iop->stop(iop_get(bytes));
    if (!stopped)
      return scalar(-1);
    module_starts.emplace(request.sequence, iop_get(bytes));
    RpcReply pending;
    pending.pending = true;
    return pending;
  }
  if (request.method != 0 && request.method != 6)
    return failure(iop_error("Unsupported LOADFILE method " +
                             std::to_string(request.method)));
  if (bytes.size() < 512)
    return failure(iop_error("Truncated LOADFILE module request"));
  const auto argument_size = iop_get(bytes, request.method == 0 ? 0 : 4);
  if (argument_size > 252)
    return failure(iop_error("LOADFILE arguments exceed 252 bytes"));
  Result<unsigned> loaded = failure(iop_error("Module source unavailable"));
  if (request.method == 0) {
    auto path = text(bytes.subspan(8, 252), 0);
    if (!path)
      return failure(path.error());
    const auto fd = files.open(*path, 1);
    if (fd < 0)
      return scalar(fd);
    auto content = files.read(fd, 1024 * 1024);
    files.close(fd);
    if (content.result < 0)
      return scalar(content.result);
    loaded = iop->load(content.bytes);
  } else {
    const auto address = iop_get(bytes);
    if (address >= iop::ram_bytes)
      return failure(iop_error("Invalid LOADFILE buffer"));
    auto content = iop->memory(address, iop::ram_bytes - address);
    if (!content)
      return failure(content.error());
    auto size = extent(*content);
    if (!size)
      return failure(size.error());
    loaded = iop->load(content->first(*size));
  }
  if (!loaded)
    return failure(loaded.error());
  auto started = iop->start(*loaded, bytes.subspan(260, argument_size));
  if (!started)
    return failure(started.error());
  module_starts.emplace(request.sequence, *loaded);
  RpcReply pending;
  pending.pending = true;
  return pending;
}
} // namespace reemotion::runtime
