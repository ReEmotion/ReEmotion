#include "iop_sif_state.hpp"
#include <cstring>

namespace reemotion::runtime {
Result<RpcReply> IopSifPeer::Impl::cdvd(std::uint32_t service,
                                        const RpcRequest &request) {
  const bool read_command =
      service == 0x80000595 && (request.method == 1 || request.method == 0x0d);
  if (request.receive_size > 4096 ||
      (request.receive_size < 4 && !(read_command && !request.receive_size)))
    return failure(iop_error("Invalid CDVD control reply size"));
  const auto args = std::span(request.arguments);
  auto &cdvd_initialized = drive->initialized;
  auto &cdvd_error = drive->error;
  RpcReply reply;
  reply.result.resize(request.receive_size);
  auto word = [&](unsigned at, unsigned value) {
    if (at + 4 <= reply.result.size())
      iop_put(reply.result, at, value);
  };
  const auto ready = disc && cdvd_initialized;
  if (service == 0x80000595 && request.method == 9) {
    if (args.size() < 20)
      return failure(iop_error("Missing CDVD stream command fields"));
    const auto sector = iop_get(args), count = iop_get(args, 4);
    const auto address = iop_get(args, 8), command = iop_get(args, 12);
    if (cdvd_pending && (command == 1 || command == 4 || command == 9)) {
      word(0, 0);
      return reply;
    }
    auto started = [&](bool accepted) -> Result<RpcReply> {
      word(0, accepted);
      if (!accepted)
        return reply;
      // Functional HLE startup primes the configured IOP ring through real
      // optical/DMA events. This admission policy is not original-kernel
      // timing.
      if (cdvd_pending)
        return failure(
            iop_error("CDVD stream startup reservation already owned"));
      const auto now = iop->time_ticks();
      if (now > UINT64_MAX - CdvdDrive::stream_start_ticks)
        return failure(iop_error("CDVD stream startup deadline overflow"));
      cdvd_pending = CdvdPending{
          request.sequence,
          drive->generation(),
          std::max(drive->deadline(), now + CdvdDrive::stream_start_ticks),
          std::move(reply),
          {},
          false,
          true};
      RpcReply pending;
      pending.pending = true;
      return pending;
    };
    switch (command) {
    case 1:
      if (iop_get(args, 16) & 0xffff0000u)
        return failure(iop_error("CDVD stream requires 2048-byte sector mode"));
      return started(drive->stream_start(sector, iop->time_ticks()));
    case 2: {
      const auto target = ee_address(address);
      const auto bytes = std::uint64_t(count) * 2048;
      if (count > 512 || target > 0x02000000 || bytes > 0x02000000 - target)
        return failure(iop_error("CDVD stream destination exceeds EE RAM"));
      if (cdvd_pending)
        return failure(iop_error("CDVD RPC reservation already owned"));
      const auto now = iop->time_ticks();
      const auto bank = drive->stream_bank_sectors();
      const auto offset = drive->stream_bank_offset();
      const auto maximum_delay =
          CdvdDrive::stream_rpc_ticks(count, bank ? bank : 1, offset);
      if (now > UINT64_MAX - maximum_delay)
        return failure(iop_error("CDVD stream RPC deadline overflow"));
      unsigned received{};
      if (drive->streaming()) {
        auto data = drive->stream_read(count, now);
        if (!data)
          return failure(data.error());
        received = unsigned(data->size() / 2048);
        word(0, received | (cdvd_error << 16));
        if (received)
          reply.writes.push_back({target, std::move(*data)});
      } else {
        word(0, (cdvd_error ? cdvd_error : 0x12u) << 16);
      }
      const auto delay =
          CdvdDrive::stream_rpc_ticks(received, bank ? bank : 1, offset);
      if (now > UINT64_MAX - delay)
        return failure(iop_error("CDVD stream RPC deadline overflow"));
      cdvd_pending = CdvdPending{request.sequence,
                                 drive->generation(),
                                 now + delay,
                                 std::move(reply),
                                 {},
                                 true,
                                 false};
      RpcReply pending;
      pending.pending = true;
      return pending;
    }
    case 7:
      word(0, drive->stream_pause(iop->time_ticks()));
      return reply;
    case 8:
      word(0, drive->stream_resume(iop->time_ticks()));
      return reply;
    case 3:
      drive->stream_stop();
      word(0, 1);
      return reply;
    case 4:
    case 9:
      return started(drive->stream_seek(sector, iop->time_ticks()));
    case 5: {
      if (!sector || sector > 512 || (address & 3))
        return failure(iop_error("Invalid CDVD stream ring extent"));
      auto buffer = iop->memory(address, sector * 2048);
      if (!buffer || !address)
        return failure(iop_error("CDVD stream ring exceeds IOP RAM"));
      word(0, drive->stream_init(*buffer, count));
      return reply;
    }
    case 6:
      word(0, drive->stream_stat());
      return reply;
    default:
      return failure(iop_error("Unsupported CDVD stream command"));
    }
  }
  if (service == 0x80000592 && request.method == 0) {
    if (args.size() < 4 || request.receive_size < 16 ||
        (iop_get(args) != 0 && iop_get(args) != 1 && iop_get(args) != 5))
      return failure(iop_error("Malformed CDVD initialization"));
    if (drive->busy())
      return failure(
          iop_error("CDVD initialization conflicts with a pending command"));
    drive->reset();
    cdvd_initialized = iop_get(args) != 5;
    cdvd_error = disc ? 0 : 0x12;
    word(12, 0xff);
    return reply;
  }
  if (service == 0x80000593) {
    switch (request.method) {
    case 3:
      word(0, disc ? 0x14 : 0);
      return reply; // PS2 DVD / no disc.
    case 4:
      word(0, cdvd_error);
      return reply;
    case 0x0c:
      word(0, ready ? (drive->busy() ? 6 : 0x0a) : 0);
      return reply; // Paused / stopped.
    case 0x16:
      word(0, ready);
      return reply;
    case 0x22:
      if (args.size() < 4 || (iop_get(args) != 1 && iop_get(args) != 2))
        return failure(iop_error("Unsupported CDVD media mode"));
      word(0, ready);
      return reply;
    case 0x27:
      if (request.receive_size < 8)
        return failure(iop_error("Missing DVD layer information"));
      word(0, ready); // Single-layer ISO profile; remaining words are zero.
      return reply;
    default:
      break;
    }
  }
  if (service == 0x80000595 && request.method == 0x0e) {
    // NDiskReady has no mode argument, unlike the separate DiskReady services.
    // It observes the actual drive; a pending read/seek is not acknowledged or
    // completed by this query. The reply still uses the ordinary SIF0 queue.
    word(0, ready && !drive->busy() ? 2 : 6);
    return reply;
  }
  if ((service == 0x8000059a || service == 0x8000059c) && request.method == 0) {
    if (args.size() < 4 || iop_get(args) > 1)
      return failure(iop_error("Invalid CDVD readiness mode"));
    word(0, ready ? 2 : 6);
    return reply;
  }
  if (service == 0x80000597 && request.method == 0) {
    const auto size = args.size();
    if (size != 0x124 && size != 0x128 && size != 0x12c)
      return failure(iop_error("Unsupported CDVD search record layout"));
    const auto path_offset = size == 0x124 ? 0x20u : 0x24u;
    const auto destination = ee_address(iop_get(args, path_offset + 256));
    if (destination > 0x02000000 - path_offset)
      return failure(iop_error("CDVD search destination is outside EE RAM"));
    auto path = text(args.subspan(path_offset, 256), 0);
    if (!path)
      return failure(path.error());
    if (!ready || (size == 0x12c && iop_get(args, 0x128)))
      return reply;
    auto entry = disc->find(*path);
    if (!entry || entry->directory)
      return reply;
    std::vector<std::byte> info(path_offset);
    iop_put(info, 0, entry->lsn);
    iop_put(info, 4, entry->size);
    std::memcpy(info.data() + 8, entry->name.data(),
                std::min<std::size_t>(16, entry->name.size()));
    reply.writes.push_back({destination, std::move(info)});
    word(0, 1);
    return reply;
  }
  if (service == 0x80000595 &&
      (request.method == 1 || request.method == 0x0d)) {
    if (args.size() < 16 || (iop_get(args, 12) & 0xffff0000u))
      return failure(iop_error("Requires CDVD 2048-byte read mode"));
    const auto lsn = iop_get(args), count = iop_get(args, 4);
    const auto destination =
        request.method == 1 ? ee_address(iop_get(args, 8)) : iop_get(args, 8);
    const auto bytes = std::uint64_t(count) * 2048;
    const auto limit = request.method == 1 ? 0x02000000u : iop::ram_bytes;
    if (destination > limit || bytes > limit - destination)
      return failure(
          iop_error("CDVD read destination or count exceeds bounds"));
    // The current SIF encoder emits one16-byte destination tag per qword.
    // Reserve room for edge/progress records and RPC_END before accepting a
    // request; never discover an oversized receive batch after file work.
    if (request.method == 1 && bytes > (REEMOTION_STUB_RAM_BYTES - 4096) / 2)
      return failure(
          iop_error("CDVD read exceeds encoded SIF0 batch capacity"));
    const bool alignment = request.method == 1 && args.size() >= 24;
    const auto remainder = alignment ? ee_address(iop_get(args, 16)) : 0;
    const auto progress = alignment ? ee_address(iop_get(args, 20)) : 0;
    const auto overlaps = [](std::uint32_t a, std::uint64_t n, std::uint32_t b,
                             std::uint64_t m) {
      return n && m && a < std::uint64_t(b) + m && b < std::uint64_t(a) + n;
    };
    if (alignment && ((!remainder || remainder > 0x02000000 - 144) ||
                      (progress && progress > 0x02000000 - 4) ||
                      overlaps(destination, bytes, remainder, 144) ||
                      (progress && (overlaps(destination, bytes, progress, 4) ||
                                    overlaps(remainder, 144, progress, 4)))))
      return failure(
          iop_error("Invalid CDVD alignment/progress output ranges"));
    if (!ready || drive->busy() || drive->streaming()) {
      if (!request.receive_size)
        return failure(
            iop_error("CDVD read requires an initialized idle drive"));
      word(0, UINT32_MAX);
      return reply;
    }
    if (lsn > disc->sectors() || count > disc->sectors() - lsn) {
      cdvd_error = 0x30;
      if (!request.receive_size)
        return failure(iop_error("CDVD read exceeds the mounted image"));
      word(0, UINT32_MAX);
      return reply;
    }
    // A guest request may span several bounded image reads. Capture the entire
    // checked range before publishing any data, including on an I/O failure.
    std::vector<std::byte> data;
    data.reserve(bytes);
    for (std::uint32_t done = 0; done < count;) {
      const auto sectors = std::min(512u, count - done);
      auto part = disc->read_sectors(lsn + done, sectors);
      if (!part) {
        cdvd_error = 0x30;
        return failure(part.error());
      }
      data.insert(data.end(), part->begin(), part->end());
      done += sectors;
    }
    if (request.method == 1) {
      if (alignment) {
        // The real SDK's end callback copies these unaligned cache-line edges.
        // Publish only the aligned body here, then the 144-byte edge record
        // and byte progress, all before RPC_END can invoke that callback.
        const auto head =
            std::min<std::uint64_t>((64 - (destination & 63)) & 63, bytes);
        const auto tail = (bytes - head) < 64
                              ? bytes - head
                              : ((std::uint64_t(destination) + bytes) & 63);
        std::vector<std::byte> edges(144);
        iop_put(edges, 0, head);
        iop_put(edges, 4, tail);
        iop_put(edges, 8, destination);
        iop_put(edges, 12, destination + bytes - tail);
        std::copy_n(data.begin(), head, edges.begin() + 16);
        std::copy_n(data.end() - tail, tail, edges.begin() + 80);
        if (bytes > head + tail)
          reply.writes.push_back({destination + std::uint32_t(head),
                                  {data.begin() + head, data.end() - tail}});
        reply.writes.push_back({remainder, std::move(edges)});
        if (progress) {
          std::vector<std::byte> position(4);
          iop_put(position, 0, bytes);
          reply.writes.push_back({progress, std::move(position)});
        }
      } else {
        reply.writes.push_back({destination, std::move(data)});
      }
    }
    if (!count)
      return reply;
    if (!drive->begin_rpc_read(lsn, count, iop->time_ticks()))
      return failure(iop_error("CDVD cannot reserve accepted RPC read"));
    if (cdvd_pending)
      return failure(iop_error("CDVD RPC reservation already owned"));
    cdvd_pending = CdvdPending{request.sequence,
                               drive->generation(),
                               drive->deadline(),
                               std::move(reply),
                               {},
                               false,
                               false};
    if (request.method == 0x0d)
      cdvd_pending->iop_write = RpcWrite{destination, std::move(data)};
    RpcReply pending;
    pending.pending = true;
    return pending;
  }
  return failure(iop_error("Unsupported CDVD service/method"));
}
} // namespace reemotion::runtime
