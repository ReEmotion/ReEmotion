#include "iop_sif_state.hpp"
#include <cstring>

namespace reemotion::runtime {
Result<RpcReply> IopSifPeer::Impl::fileio_extended(const RpcRequest &request) {
  const auto args = std::span(request.arguments);
  const auto valid = [](std::uint32_t address, std::size_t bytes) {
    return address && address <= 0x02000000 && bytes <= 0x02000000 - address;
  };
  if (request.method == 255) {
    if (args.size() != 8 ||
        (request.receive_size != 4 && request.receive_size != 8))
      return failure(iop_error("Malformed extended FileIO initialization"));
    std::array<std::uint32_t, 2> buffers{ee_address(iop_get(args)),
                                         ee_address(iop_get(args, 4))};
    for (auto address : buffers)
      if ((address & 15) || !valid(address, 0x440))
        return failure(iop_error("Invalid extended FileIO completion buffer"));
    RpcReply reply;
    reply.result.assign(request.receive_size, std::byte{'.'});
    auto version = boot_info.image_version;
    for (std::uint32_t i = 4; i; --i) {
      reply.result[i - 1] = std::byte('0' + version % 10);
      version /= 10;
    }
    fileio_results = buffers;
    return reply;
  }
  if (!fileio_results[0] || request.receive_size != 4 || args.size() < 12)
    return failure(
        iop_error("Extended FileIO operation before initialization"));
  const auto result_address = ee_address(iop_get(args, 4));
  const auto result_size = iop_get(args, 8);
  if (result_size != (request.method == 22 ? 8u : 4u) ||
      !valid(result_address, result_size))
    return failure(iop_error("Invalid extended FileIO result range"));
  RpcReply reply;
  std::vector<std::byte> completion(32);
  iop_put(completion, 0, iop_get(args)); // Guest semaphore identity.
  iop_put(completion, 4, request.method);
  iop_put(completion, 8, iop_get(args, 4));
  iop_put(completion, 12, result_size);
  std::int64_t result{};
  switch (request.method) {
  case 0: {
    if (args.size() < 276)
      return failure(iop_error("Malformed extended FileIO open"));
    auto path = text(args.subspan(20, 256), 0);
    if (!path)
      return failure(path.error());
    result = files.open(*path, iop_get(args, 12), iop_get(args, 16));
    break;
  }
  case 1:
  case 10:
    if (args.size() < 16)
      return failure(iop_error("Malformed extended FileIO close"));
    result = files.close(iop_get(args, 12));
    break;
  case 2: {
    if (args.size() < 24)
      return failure(iop_error("Malformed extended FileIO read"));
    const auto destination = ee_address(iop_get(args, 16));
    const auto bytes = iop_get(args, 20);
    if (!valid(destination, bytes))
      return failure(iop_error("Extended FileIO read exceeds EE RAM"));
    auto data = files.read(iop_get(args, 12), bytes);
    result = data.result;
    if (result > 0)
      reply.writes.push_back({destination, std::move(data.bytes)});
    break;
  }
  case 3: {
    if (args.size() < 92)
      return failure(iop_error("Malformed extended FileIO write"));
    const auto source = ee_address(iop_get(args, 16));
    const auto bytes = iop_get(args, 20), prefix = iop_get(args, 24);
    if (bytes > (1u << 20) || prefix > 64 || prefix > bytes ||
        !valid(source, bytes))
      return failure(iop_error("Invalid extended FileIO write range"));
    std::vector<std::byte> data(args.begin() + 28, args.begin() + 28 + prefix);
    auto rest = port->capture_ee(source + prefix, bytes - prefix);
    if (!rest)
      return failure(rest.error());
    data.insert(data.end(), rest->begin(), rest->end());
    result = files.write(iop_get(args, 12), data);
    break;
  }
  case 4:
  case 22: {
    const bool wide = request.method == 22;
    if (args.size() < (wide ? 32u : 24u) || (wide && result_size < 8))
      return failure(iop_error("Malformed extended FileIO seek"));
    const auto offset =
        wide ? std::int64_t(std::uint64_t(iop_get(args, 16)) |
                            (std::uint64_t(iop_get(args, 20)) << 32))
             : std::int64_t(std::int32_t(iop_get(args, 16)));
    result =
        files.seek(iop_get(args, 12), offset, iop_get(args, wide ? 24 : 20));
    if (wide)
      iop_put(completion, 20, std::uint64_t(result) >> 32);
    break;
  }
  case 6:
  case 7:
  case 8:
  case 9: {
    const auto at = request.method == 7 ? 16u : 12u;
    if (args.size() < at + 256)
      return failure(iop_error("Malformed extended FileIO pathname"));
    auto path = text(args.subspan(at, 256), 0);
    if (!path)
      return failure(path.error());
    result = request.method == 7   ? files.mkdir(*path, iop_get(args, 12))
             : request.method == 9 ? files.dopen(*path)
                                   : files.remove(*path, request.method == 8);
    break;
  }
  case 11:
  case 12: {
    const bool stat = request.method == 12;
    if (args.size() < (stat ? 272u : 20u))
      return failure(iop_error("Malformed extended FileIO metadata request"));
    const auto destination = ee_address(iop_get(args, stat ? 12 : 16));
    if (!valid(destination, stat ? 40 : 320))
      return failure(iop_error("Extended FileIO metadata exceeds EE RAM"));
    HostFileRead data;
    if (stat) {
      auto path = text(args.subspan(16, 256), 0);
      if (!path)
        return failure(path.error());
      data = files.stat(*path);
    } else {
      data = files.dread(iop_get(args, 12), true);
    }
    result = data.result;
    completion.resize(stat ? 64 : 344);
    iop_put(completion, 20, iop_get(args, stat ? 12 : 16));
    if ((stat && result == 0) || (!stat && result > 0)) {
      const auto size = stat ? 40u : 320u;
      if (data.bytes.size() < size)
        return failure(iop_error("Invalid extended FileIO metadata result"));
      std::copy_n(data.bytes.begin(), size, completion.begin() + 24);
    }
    break;
  }
  default:
    return failure(iop_error("Unsupported extended FileIO method " +
                             std::to_string(request.method)));
  }
  iop_put(completion, 16, result);
  reply.writes.push_back({fileio_results[0], std::move(completion)});
  // RPC acceptance and file completion are distinct SIF commands. Complete
  // actual file work before queuing either; the EE handler copies its result
  // and wakes the guest semaphore. Do not write that result pointer directly.
  reply.result.resize(4);
  iop_put(reply.result, 0, 1);
  reply.completion_command = 0x80000011;
  return reply;
}
} // namespace reemotion::runtime
