#pragma once
#include "reemotion/runtime/vif1_port.hpp"
#include "reemotion/support/coroutine/notification.hpp"
#include "reemotion/support/result.hpp"
#include <memory>
#include <stop_token>
#include <string>

namespace reemotion::runtime::detail {
// One EE producer and one VIF1/VU1 worker. Frames/backings stay with the
// session through cancellation and join; no guest pointer crosses the port.
class Vif1Transport {
  struct Impl;
  std::unique_ptr<Impl> impl_;
  explicit Vif1Transport(std::unique_ptr<Impl>);
  friend struct Vif1TransportTestAccess;

public:
  ~Vif1Transport();
  Vif1Transport(const Vif1Transport &) = delete;
  Vif1Transport &operator=(const Vif1Transport &) = delete;
  static Result<std::unique_ptr<Vif1Transport>>
  create(std::uint64_t diagnostic_pair_limit = 0, std::stop_token = {},
         support::coroutine::Notification *pause_wake = nullptr);
  Vif1Port port() noexcept;
  void bind_gif(GifInputPort) noexcept;
  void stop() noexcept;
  // EE owner requests; worker acknowledges only at a preserved slice boundary.
  void set_paused(bool) noexcept;
  bool paused() const noexcept;
  bool stopped() const noexcept;
  // EE-owner only; idempotent, joins even after failures. Returned observations
  // include the final committed prefix. No Runtime may retain worker
  // references.
  Vif1Observation finish();
  std::string error() const;
};
} // namespace reemotion::runtime::detail
