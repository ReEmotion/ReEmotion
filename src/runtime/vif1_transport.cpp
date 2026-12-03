#include "reemotion/support/crash.hpp"
#include "vif1_transport_internal.hpp"

namespace reemotion::runtime::detail {
using namespace vif1_message;
Vif1Transport::Vif1Transport(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
Vif1Transport::~Vif1Transport() { impl_->finish(); }
Result<std::unique_ptr<Vif1Transport>>
Vif1Transport::create(std::uint64_t limit, std::stop_token stop,
                      support::coroutine::Notification *pause_wake) {
  auto impl = std::make_unique<Impl>(limit);
  impl->pause_wake = pause_wake;
  if (!impl->payload || !impl->gif_payload)
    return failure(Error{std::make_error_code(std::errc::not_enough_memory),
                         "Cannot allocate VIF1 payload ring"});
  const auto status = ::pthread_create(
      &impl->thread, nullptr,
      [](void *p) -> void * {
        auto &self = *static_cast<Impl *>(p);
        if (auto stack = support::initialize_crash_thread(); !stack) {
          self.worker_error = stack.error().message;
          self.stop();
        } else {
          self.run();
        }
        return nullptr;
      },
      impl.get());
  if (status)
    return failure(Error{std::error_code(status, std::generic_category()),
                         "Cannot start VIF1/VU1 thread"});
  impl->started = true;
  impl->cancellation.emplace(stop, Impl::Cancel{impl.get()});
  return std::unique_ptr<Vif1Transport>(new Vif1Transport(std::move(impl)));
}
void Vif1Transport::bind_gif(GifInputPort port) noexcept {
  impl_->gif_port = port;
}
void Vif1Transport::stop() noexcept { impl_->stop(); }
void Vif1Transport::set_paused(bool value) noexcept {
  impl_->pause_requested.store(value, std::memory_order_release);
  impl_->signal();
}
bool Vif1Transport::paused() const noexcept {
  return impl_->paused.load(std::memory_order_acquire);
}
bool Vif1Transport::stopped() const noexcept {
  return impl_->stopped.load(std::memory_order_acquire);
}
Vif1Observation Vif1Transport::finish() { return impl_->finish(); }
std::string Vif1Transport::error() const { return impl_->ee_error; }
Vif1Port Vif1Transport::port() noexcept {
  return {impl_.get(),
          [](void *p, std::span<const std::byte> bytes, bool fifo,
             std::uint64_t cost, std::uint64_t &sequence) -> std::uint32_t {
            auto &s = *static_cast<Impl *>(p);
            if (cost < s.cost || bytes.size() > payload_capacity ||
                (fifo && bytes.size() > 16))
              return 3;
            s.cost = cost;
            if (!s.submit({.kind = fifo ? Kind::fifo : Kind::dma}, bytes,
                          &sequence))
              return 4;
            if (!fifo) {
              s.tracked_input = sequence;
              s.input_progress = {};
            }
            return 0;
          },
          [](void *p, std::uint64_t sequence,
             Vif1InputProgress &out) -> std::uint32_t {
            auto &s = *static_cast<Impl *>(p);
            s.poll_replies();
            if (sequence != s.tracked_input)
              return 4;
            out = s.input_progress;
            return s.failed || s.stopped.load(std::memory_order_acquire)
                       ? 4
                       : out.status;
          },
          [](void *p, std::uint32_t reg, std::uint32_t &out) -> std::uint32_t {
            auto &s = *static_cast<Impl *>(p);
            if (!readable(reg))
              return 3;
            if (!s.available())
              return 4;
            if (reg == 0 || (s.observation.registers[0] & 0x400)) {
              out = s.observation.registers[reg / 16];
              return 0;
            }
            Reply reply;
            auto status = s.query({.kind = Kind::read, .address = reg}, reply);
            if (!status)
              out = reply.lo;
            return status;
          },
          [](void *p, std::uint32_t reg, std::uint32_t value) -> std::uint32_t {
            auto &s = *static_cast<Impl *>(p);
            if (!writable(reg, value))
              return 3;
            if (reg == 0x10 && (value & 1))
              return s.control_call(ControlKind::reset_vif);
            if (reg == 0x10 && (value & 8))
              return s.control_call(ControlKind::stc);
            Reply reply;
            return s.query({.kind = Kind::write, .lo = value, .address = reg},
                           reply);
          },
          [](void *p, std::uint32_t address, std::uint32_t width,
             unsigned __int128 &out) -> std::uint32_t {
            if (!memory_access(address, width))
              return 3;
            Reply reply;
            auto status = static_cast<Impl *>(p)->query(
                {.kind = Kind::memory_read, .address = address, .width = width},
                reply);
            if (!status)
              out = static_cast<unsigned __int128>(reply.hi) << 64 | reply.lo;
            return status;
          },
          [](void *p, std::uint32_t address, std::uint32_t width,
             std::uint64_t lo, std::uint64_t hi) -> std::uint32_t {
            if (!memory_access(address, width))
              return 3;
            Reply reply;
            return static_cast<Impl *>(p)->query({.kind = Kind::memory_write,
                                                  .lo = lo,
                                                  .hi = hi,
                                                  .address = address,
                                                  .width = width},
                                                 reply);
          },
          [](void *p, std::uint64_t cost) -> std::uint32_t {
            auto &s = *static_cast<Impl *>(p);
            if (cost < s.cost)
              return 4;
            s.cost = cost;
            return s.available() ? 0 : 4;
          },
          [](void *p) {
            return static_cast<Impl *>(p)->control_call(ControlKind::reset_vu);
          },
          [](void *p, Vif1InputProgress &out) {
            auto &s = *static_cast<Impl *>(p);
            const auto status = s.control_call(ControlKind::discard);
            out = s.control_progress;
            return status;
          },
          [](void *p) {
            Reply reply;
            return static_cast<Impl *>(p)->query({.kind = Kind::barrier},
                                                 reply);
          },
          [](void *p) -> const Vif1Observation & {
            return static_cast<Impl *>(p)->observation;
          }};
}
} // namespace reemotion::runtime::detail
