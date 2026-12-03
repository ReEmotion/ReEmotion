#include "multimedia_transport_internal.hpp"
#include "reemotion/support/crash.hpp"

namespace reemotion::runtime::detail {
MultimediaTransport::MultimediaTransport(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
Result<std::unique_ptr<MultimediaTransport>>
MultimediaTransport::create(std::shared_ptr<AudioBuffer> audio) {
  static_assert(sizeof(Impl) + 4 * 4096 < 256 * 1024);
  auto impl = std::unique_ptr<Impl>(new (std::nothrow) Impl);
  if (!impl)
    return failure(Error{std::make_error_code(std::errc::not_enough_memory),
                         "Cannot allocate multimedia transport"});
  impl->audio = std::move(audio);
  impl->sound = std::make_unique<Spu2>();
  const auto error = ::pthread_create(
      &impl->thread, nullptr,
      [](void *p) -> void * {
        auto &self = *static_cast<Impl *>(p);
        if (auto stack = support::initialize_crash_thread(); !stack) {
          self.stopped.store(true);
          self.owner_wake.signal();
          self.worker_wake.signal();
        } else {
          self.run();
        }
        return nullptr;
      },
      impl.get());
  if (error)
    return failure(Error{std::error_code(error, std::generic_category()),
                         "Cannot create multimedia worker"});
  impl->started = true;
  return std::unique_ptr<MultimediaTransport>(
      new MultimediaTransport(std::move(impl)));
}
MultimediaTransport::~MultimediaTransport() { finish(); }
void MultimediaTransport::finish() {
  stop();
  if (impl_->started) {
    (void)::pthread_join(impl_->thread, nullptr);
    impl_->started = false;
    profiling::publish(impl_->profile.take());
  }
}
std::uint32_t MultimediaTransport::render(std::uint32_t frames,
                                          std::uint32_t &irq) {
  if (frames > 256)
    return REEMOTION_RUNTIME_UNSUPPORTED;
  Impl::Message message{.kind = Impl::Kind::render, .size = frames};
  const auto status = impl_->request(message);
  if (!status)
    irq = message.value;
  return status;
}
std::uint32_t MultimediaTransport::irq_mask() const { return impl_->owner_irq; }
void MultimediaTransport::stop() noexcept {
  impl_->stopped.store(true);
  impl_->owner_wake.signal();
  impl_->worker_wake.signal();
}
std::uint32_t MultimediaTransport::reset() {
  Impl::Message message{.kind = Impl::Kind::reset};
  return impl_->request(message);
}
std::uint32_t MultimediaTransport::read(std::uint32_t address,
                                        std::uint32_t width,
                                        std::uint32_t &value) {
  Impl::Message message{
      .kind = Impl::Kind::read, .address = address, .width = width};
  const auto status = impl_->request(message);
  if (!status)
    value = message.value;
  return status;
}
std::uint32_t MultimediaTransport::write(std::uint32_t address,
                                         std::uint32_t width,
                                         std::uint32_t value) {
  Impl::Message message{.kind = Impl::Kind::write,
                        .address = address,
                        .width = width,
                        .value = value};
  return impl_->request(message);
}
std::uint32_t MultimediaTransport::dma(std::uint32_t core, bool to_sound,
                                       std::span<std::byte> bytes,
                                       std::uint32_t &consumed) {
  consumed = 0;
  if (core > 1 || bytes.empty() || bytes.size() > 4096 || bytes.size() % 4)
    return REEMOTION_RUNTIME_UNSUPPORTED;
  Impl::Message message{.kind = Impl::Kind::dma,
                        .address = core,
                        .value = to_sound,
                        .size = std::uint32_t(bytes.size())};
  if (to_sound)
    std::copy(bytes.begin(), bytes.end(), message.bytes.begin());
  const auto status = impl_->request(message);
  if (!status) {
    consumed = message.consumed;
    if (!to_sound)
      std::copy_n(message.bytes.begin(), consumed, bytes.begin());
  }
  return status;
}
} // namespace reemotion::runtime::detail
