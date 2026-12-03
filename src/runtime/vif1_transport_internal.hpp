#pragma once
#include "reemotion/runtime/vu1.hpp"
#include "reemotion/support/spsc_ring_buffer.hpp"
#include "vif1_transport.hpp"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <optional>
#include <pthread.h>

namespace reemotion::runtime::detail {
namespace vif1_message {
constexpr std::uint32_t payload_capacity = 32U << 20;
enum class Kind : std::uint32_t {
  dma,
  fifo,
  read,
  write,
  memory_read,
  memory_write,
  barrier
};
enum class ControlKind : std::uint32_t { reset_vif, reset_vu, discard, stc };
struct Command {
  Kind kind{};
  std::uint64_t sequence{}, generation{}, cost{}, offset{}, lo{}, hi{};
  std::uint32_t size{}, address{}, width{};
};
struct Reply {
  std::uint64_t sequence{}, generation{}, released{}, lo{}, hi{};
  Vif1Observation observation;
  Vif1InputProgress progress;
  bool input{}, query{}, gif{};
  GifOperation operation{};
  std::uint32_t gif_size{}, gif_value{};
  std::uint64_t gif_sequence{};
  std::array<char, 160> error{};
};
struct Control {
  ControlKind kind{};
  std::uint64_t generation{}, fence{};
};
inline bool memory_access(std::uint32_t address, std::uint32_t width) {
  return (width == 1 || width == 2 || width == 4 || width == 8 ||
          width == 16) &&
         !(address & (width - 1)) && address >= 0x11008000 &&
         address < 0x11010000 && width <= 0x4000 - (address & 0x3fff);
}
inline bool readable(std::uint32_t reg) {
  return !(reg & 15) && ((reg <= 0xe0) || (reg >= 0x100 && reg <= 0x170));
}
inline bool writable(std::uint32_t reg, std::uint32_t value) {
  return (reg == 0 && !(value & ~(1u << 23))) ||
         (reg == 0x10 && !(value & ~9u)) || (reg == 0x20 && !(value & ~7u)) ||
         reg == 0x30;
}
} // namespace vif1_message
using namespace vif1_message;

struct Vif1Transport::Impl {
  support::SpscRingBuffer<Command, 1024> commands;
  support::SpscRingBuffer<Reply, 1024> replies;
  std::unique_ptr<std::byte[]> payload{new (std::nothrow)
                                           std::byte[payload_capacity]};
  std::unique_ptr<std::byte[]> gif_payload{new (std::nothrow)
                                               std::byte[payload_capacity]};
  // Worker writes payload before the reply publication; it cannot reuse it
  // until EE acknowledges consumption or performs an owner-serialized reset.
  std::atomic<std::uint64_t> gif_ack{};
  std::uint32_t gif_ack_status{};
  pthread_t thread{};
  bool started{}, joined{};
  std::atomic<bool> stopped{};
  std::atomic<bool> pause_requested{}, paused{};
  support::coroutine::Notification *pause_wake{};
  std::mutex mutex;
  std::condition_variable condition;
  std::uint64_t notification{};
  // Single outstanding reset/STC mailbox. Release/acquire transfers the whole
  // record; the EE does not rewrite it before consuming its acknowledgment.
  Control control;
  std::atomic<std::uint64_t> control_sent{}, control_done{};
  struct ControlReply {
    Vif1Observation observation;
    std::uint64_t released{};
    std::uint32_t status{};
    std::uint64_t input_sequence{};
    Vif1InputProgress input_progress;
  } control_reply;
  struct Cancel {
    Impl *self;
    void operator()() const noexcept { self->stop(); }
  };
  std::optional<std::stop_callback<Cancel>> cancellation;

  // EE-owned endpoint, never accessed by the worker.
  std::uint64_t generation = 1, sequence{}, written{}, released{}, cost{};
  std::uint64_t tracked_input{}, completed_query{}, finished_sequence{};
  Vif1InputProgress input_progress;
  Vif1InputProgress control_progress;
  Reply query_reply;
  Vif1Observation observation;
  std::string ee_error;
  bool failed{};
  GifInputPort gif_port;
  std::optional<Reply> gif_request;
  std::uint32_t gif_cursor{};

  // Worker-owned state. No EE, guest RAM, Machine or package pointer.
  Vu1 vu;
  EeVif vif{1};
  std::uint64_t diagnostic_limit{}, worker_generation = 1, consumed{},
                                    completed{};
  std::uint64_t last_dma_sequence{};
  Vif1InputProgress last_dma_progress;
  std::string worker_error;
  struct Input {
    Command command;
    std::uint32_t cursor{};
    bool reported{};
  };
  std::optional<Input> active_input;
  std::optional<Reply> pending_reply;
  bool drain_fifo{};
  std::optional<Reply> gif_reply;
  bool gif_waiting{};
  std::uint64_t gif_sequence{};
  Vif1Observation final_observation;

  explicit Impl(std::uint64_t limit) : diagnostic_limit(limit) {
    vif.bind(vu.micro(), vu.data(),
             {this,
              [](void *p, std::uint32_t pc, bool resume) {
                auto &s = *static_cast<Impl *>(p);
                return s.vu.begin(pc, resume, s.vif.inputs(),
                                  s.diagnostic_limit);
              },
              [](void *p, bool all) {
                return static_cast<Impl *>(p)->request_gif(
                    all ? GifOperation::wait_all : GifOperation::wait12, 0, {});
              },
              [](void *p) { return static_cast<Impl *>(p)->vu.busy(); },
              [](void *p, GifOperation op, std::uint32_t value,
                 std::span<const std::byte> bytes) {
                return static_cast<Impl *>(p)->request_gif(op, value, bytes);
              }});
    vu.bind_gif(this, [](void *p, std::uint32_t address) {
      return static_cast<Impl *>(p)->kick(address);
    });
    observation = snapshot();
  }
  Vif1Observation snapshot() const {
    Vif1Observation value;
    for (std::uint32_t i = 0; i < value.registers.size(); ++i)
      (void)vif.read(i * 16, value.registers[i]);
    value.inputs = vif.inputs();
    value.busy = vu.busy();
    value.starts = vu.starts();
    value.retired = vu.retired();
    value.native_blocks = vu.native_blocks();
    value.interpreted_blocks = vu.interpreted_blocks();
    return value;
  }
  std::uint64_t ticket() {
    std::lock_guard lock(mutex);
    return notification;
  }
  void signal() noexcept {
    {
      std::lock_guard lock(mutex);
      ++notification;
    }
    condition.notify_all();
  }
  void wait(std::uint64_t seen) {
    std::unique_lock lock(mutex);
    condition.wait(lock, [&] {
      return notification != seen || stopped.load(std::memory_order_acquire);
    });
  }
  void stop() noexcept {
    stopped.store(true, std::memory_order_release);
    signal();
    if (pause_wake)
      pause_wake->notify();
  }
  // Only the EE endpoint calls the bound owner-local capability.
  void service_gif() {
    if (!gif_request)
      return;
    auto &request = *gif_request;
    if (request.generation != generation) {
      gif_request.reset();
      return;
    }
    auto result = gif_port.transfer
                      ? gif_port.transfer(gif_port.owner, request.operation,
                                          request.gif_value,
                                          {gif_payload.get() + gif_cursor,
                                           request.gif_size - gif_cursor})
                      : GifProgress{3};
    if (result.consumed > request.gif_size - gif_cursor ||
        (!result.status && result.complete &&
         result.consumed != request.gif_size - gif_cursor))
      result = {4};
    gif_cursor += result.consumed;
    if (!result.status && !result.complete)
      return;
    gif_ack_status = result.status;
    gif_ack.store(request.gif_sequence, std::memory_order_release);
    gif_request.reset();
    signal();
  }
  std::uint32_t request_gif(GifOperation operation, std::uint32_t value,
                            std::span<const std::byte> bytes) {
    if (gif_waiting) {
      if (gif_ack.load(std::memory_order_acquire) != gif_sequence)
        return 5;
      gif_waiting = false;
      return gif_ack_status;
    }
    if (bytes.size() > payload_capacity || gif_sequence == UINT64_MAX)
      return 4;
    if (!bytes.empty() && bytes.data() != gif_payload.get())
      std::memcpy(gif_payload.get(), bytes.data(), bytes.size());
    auto reply = make_reply();
    reply.gif = true;
    reply.operation = operation;
    reply.gif_value = value;
    reply.gif_size = bytes.size();
    reply.gif_sequence = ++gif_sequence;
    gif_reply = reply;
    gif_waiting = true;
    return 5;
  }
  std::uint32_t kick(std::uint32_t address) {
    if (gif_waiting)
      return request_gif(GifOperation::path1, 0, {});
    const auto memory = vu.data();
    std::uint32_t cursor = (address & 1023) * 16, size{};
    for (;;) {
      if (stopped.load(std::memory_order_acquire) ||
          control_sent.load(std::memory_order_acquire) !=
              control_done.load(std::memory_order_relaxed))
        return 5;
      std::uint64_t tag{};
      for (std::uint32_t i = 0; i < 8; ++i)
        tag |= std::uint64_t(memory[(cursor + i) & 0x3fff]) << (8 * i);
      const auto loops = std::uint32_t(tag & 0x7fff);
      const auto regs =
          std::uint32_t(tag >> 60) ? std::uint32_t(tag >> 60) : 16;
      const auto flag = (tag >> 58) & 3;
      const auto qwords = flag == 0   ? loops * regs
                          : flag == 1 ? (loops * regs + 1) / 2
                                      : loops;
      auto count = (qwords + 1) * 16;
      if (count > payload_capacity - size)
        return 4;
      while (count) {
        const auto part = std::min(count, 0x4000u - cursor);
        std::memcpy(gif_payload.get() + size, memory.data() + cursor, part);
        size += part;
        count -= part;
        cursor = (cursor + part) & 0x3fff;
      }
      if (tag & 0x8000)
        break;
    }
    return request_gif(GifOperation::path1, 0, {gif_payload.get(), size});
  }
  void poll_replies() {
    Reply reply;
    bool received = false;
    while (replies.try_pop(reply)) {
      received = true;
      if (reply.generation != generation)
        continue;
      if (reply.gif) {
        gif_request = reply;
        gif_cursor = 0;
      }
      released = reply.released;
      observation = reply.observation;
      if (reply.input && reply.sequence == tracked_input)
        input_progress = reply.progress;
      if (reply.query) {
        completed_query = reply.sequence;
        query_reply = reply;
      }
      if (reply.query || (reply.input && reply.progress.complete))
        finished_sequence = std::max(finished_sequence, reply.sequence);
      if (reply.progress.status) {
        failed = true;
        if (ee_error.empty())
          ee_error = reply.error.data();
      }
    }
    service_gif();
    observation.pending =
        finished_sequence < sequence || gif_request.has_value();
    if (received)
      signal();
  }
  bool available() {
    poll_replies();
    return !stopped.load(std::memory_order_acquire) && !failed;
  }
  bool submit(Command command, std::span<const std::byte> bytes = {},
              std::uint64_t *id = nullptr) {
    if (bytes.size() > payload_capacity || sequence == UINT64_MAX)
      return false;
    for (;;) {
      const auto seen = ticket();
      if (!available())
        return false;
      if (written - released + bytes.size() <= payload_capacity)
        break;
      wait(seen);
    }
    command.generation = generation;
    command.sequence = sequence + 1;
    command.cost = cost;
    command.offset = written;
    command.size = bytes.size();
    const auto first = std::min<std::size_t>(
        bytes.size(), payload_capacity - written % payload_capacity);
    if (first)
      std::memcpy(payload.get() + written % payload_capacity, bytes.data(),
                  first);
    if (bytes.size() > first)
      std::memcpy(payload.get(), bytes.data() + first, bytes.size() - first);
    for (;;) {
      const auto seen = ticket();
      if (!available())
        return false;
      if (commands.try_push(command))
        break;
      wait(seen);
    }
    ++sequence;
    written += bytes.size();
    observation.pending = true;
    if (id)
      *id = sequence;
    signal();
    return true;
  }
  std::uint32_t query(Command command, Reply &result) {
    std::uint64_t id{};
    if (!submit(command, {}, &id))
      return 4;
    for (;;) {
      const auto seen = ticket();
      poll_replies();
      if (completed_query == id) {
        result = query_reply;
        return result.progress.status;
      }
      if (failed || stopped.load(std::memory_order_acquire))
        return 4;
      wait(seen);
    }
  }
  std::uint32_t control_call(ControlKind kind) {
    if (!available())
      return 4;
    if (kind != ControlKind::stc) {
      if (generation == UINT64_MAX)
        return 4;
      gif_request.reset();
      if (gif_port.cancel_request)
        gif_port.cancel_request(gif_port.owner);
      ++generation;
    }
    const auto serial = control_sent.load(std::memory_order_relaxed) + 1;
    if (!serial)
      return 4;
    control = {kind, generation, sequence};
    control_sent.store(serial, std::memory_order_release);
    signal();
    for (;;) {
      const auto seen = ticket();
      poll_replies();
      if (control_done.load(std::memory_order_acquire) == serial)
        break;
      if (failed || stopped.load(std::memory_order_acquire))
        return 4;
      wait(seen);
    }
    observation = control_reply.observation;
    released = control_reply.released;
    control_progress = control_reply.input_sequence == tracked_input
                           ? control_reply.input_progress
                           : Vif1InputProgress{};
    if (kind != ControlKind::stc) {
      tracked_input = 0;
      input_progress = {};
      finished_sequence = sequence;
    }
    observation.pending = finished_sequence < sequence;
    if (control_reply.status) {
      failed = true;
      ee_error = "VIF1 control failed after acceptance";
    }
    return control_reply.status;
  }
  bool handle_control() {
    const auto serial = control_sent.load(std::memory_order_acquire);
    if (serial == control_done.load(std::memory_order_relaxed))
      return false;
    const auto request = control;
    // STC may release a stalled input prefix, but cannot jump ahead of input
    // which has not yet reached that stall. Reset/stop never wait for the FIFO.
    if (request.kind == ControlKind::stc && !vif.stalled() &&
        completed < request.fence)
      return false;
    std::uint32_t status{};
    if (request.kind == ControlKind::stc) {
      status = vif.write(0x10, 8);
    } else {
      worker_generation = request.generation;
      pending_reply.reset();
      gif_reply.reset();
      gif_waiting = false;
      if (active_input)
        consumed = active_input->command.offset + active_input->command.size;
      active_input.reset();
      Command discarded;
      while (commands.try_pop(discarded))
        consumed = discarded.offset + discarded.size;
      completed = request.fence;
      drain_fifo = false;
      if (request.kind == ControlKind::reset_vif)
        vif.reset();
      else
        vif.discard_input();
      if (request.kind == ControlKind::reset_vu)
        vu.reset();
      worker_error.clear();
    }
    control_reply = {snapshot(), consumed, status ? 4u : 0u, last_dma_sequence,
                     last_dma_progress};
    control_done.store(serial, std::memory_order_release);
    signal();
    return true;
  }
  Reply make_reply(std::uint64_t id = 0) const {
    Reply reply;
    reply.sequence = id;
    reply.generation = worker_generation;
    reply.released = consumed;
    reply.observation = snapshot();
    return reply;
  }
  void fail(Reply &reply, std::string message) {
    worker_error = std::move(message);
    reply.progress.status = 4;
    std::copy_n(worker_error.data(),
                std::min(worker_error.size(), reply.error.size() - 1),
                reply.error.data());
  }
  bool process_input() {
    auto &input = *active_input;
    const auto &c = input.command;
    const auto at = (c.offset + input.cursor) % payload_capacity;
    const auto size =
        std::min<std::uint32_t>(c.size - input.cursor, payload_capacity - at);
    const auto bytes = std::span<const std::byte>(payload.get() + at, size);
    const auto previous = input.cursor;
    std::uint32_t status{};
    if (c.kind == Kind::fifo) {
      status = vif.feed(bytes);
      input.cursor += status ? 0 : size;
    } else {
      const auto progress = vif.consume(bytes);
      input.cursor += progress.consumed;
      status = progress.status;
    }
    consumed = c.offset + input.cursor;
    const bool done = input.cursor == c.size;
    if (input.reported && previous == input.cursor && !status && !done)
      return false;
    input.reported = true;
    auto reply = make_reply(c.sequence);
    reply.input = true;
    reply.progress = {status ? 4u : 0u, input.cursor, done, vif.stalled()};
    if (c.kind == Kind::dma) {
      last_dma_sequence = c.sequence;
      last_dma_progress = reply.progress;
    }
    if (status)
      fail(reply, "VIF1 input failed after acceptance; CODE=" +
                      std::to_string(reply.observation.registers[8]) + "; " +
                      vu.error());
    pending_reply = reply;
    if (done || status) {
      completed = c.sequence;
      active_input.reset();
    }
    return true;
  }
  void execute(Command c) {
    if (c.generation != worker_generation) {
      consumed = c.offset + c.size;
      return;
    }
    if (c.kind == Kind::dma || c.kind == Kind::fifo) {
      active_input = Input{c};
      process_input();
      return;
    }
    auto reply = make_reply(c.sequence);
    reply.query = true;
    std::uint32_t status{};
    unsigned __int128 value{};
    switch (c.kind) {
    case Kind::read: {
      std::uint32_t word{};
      status = vif.read(c.address, word);
      value = word;
      break;
    }
    case Kind::write:
      status = vif.write(c.address, c.lo);
      break;
    case Kind::memory_read:
      status = vu.read(c.address, c.width, value);
      break;
    case Kind::memory_write:
      status = vu.write(c.address, c.width, c.lo, c.hi);
      break;
    default:
      break;
    }
    completed = c.sequence;
    reply.lo = value;
    reply.hi = value >> 64;
    reply.observation = snapshot();
    if (status)
      fail(reply, "VIF1 request failed after acceptance");
    pending_reply = reply;
  }
  void run() {
    (void)::pthread_setname_np(::pthread_self(), "reemotion-vu1");
    for (;;) {
      const auto seen = ticket();
      if (stopped.load(std::memory_order_acquire))
        break;
      const bool pause = pause_requested.load(std::memory_order_acquire);
      if (paused.load(std::memory_order_relaxed) != pause) {
        paused.store(pause, std::memory_order_release);
        if (pause_wake)
          pause_wake->notify();
      }
      if (pause) {
        wait(seen);
        continue;
      }
      if (handle_control())
        continue;
      if (pending_reply) {
        if (replies.try_push(*pending_reply)) {
          pending_reply.reset();
          signal();
          continue;
        }
        wait(seen);
        continue;
      }
      if (gif_reply) {
        gif_reply->observation = snapshot();
        if (replies.try_push(*gif_reply)) {
          gif_reply.reset();
          signal();
          continue;
        }
        wait(seen);
        continue;
      }
      if (gif_waiting) {
        if (gif_ack.load(std::memory_order_acquire) != gif_sequence) {
          wait(seen);
          continue;
        }
        if (!vu.busy() && !active_input)
          drain_fifo = true;
      }
      if (!worker_error.empty()) {
        wait(seen);
        continue;
      }
      if (vu.busy()) {
        const auto status = vu.step();
        if (status || !vu.busy()) {
          auto reply = make_reply();
          if (status)
            fail(reply, "VU1 execution failed after acceptance; micro-PC=" +
                            std::to_string(vu.state().micro_pc) + "; " +
                            vu.error());
          pending_reply = reply;
          drain_fifo = !status;
        }
        continue;
      }
      if (drain_fifo) {
        drain_fifo = false;
        const auto status = vif.feed({});
        auto reply = make_reply();
        if (status)
          fail(reply, "VIF1 retained FIFO failed after acceptance");
        pending_reply = reply;
        continue;
      }
      if (active_input) {
        // consume() admits MARK through an IRQ stall. Stop retrying when its
        // committed cursor has not changed; STC/control notification resumes.
        if (process_input()) {
          continue;
        }
        wait(seen);
        continue;
      }
      Command command;
      if (commands.try_pop(command)) {
        signal();
        execute(command);
        continue;
      }
      wait(seen);
    }
    vu.halt();
    final_observation = snapshot();
  }
  Vif1Observation finish() {
    cancellation.reset();
    stop();
    if (started && !joined) {
      if (::pthread_join(thread, nullptr))
        std::abort();
      joined = true;
      observation = final_observation;
      if (ee_error.empty())
        ee_error = worker_error;
    }
    return observation;
  }
};

} // namespace reemotion::runtime::detail
