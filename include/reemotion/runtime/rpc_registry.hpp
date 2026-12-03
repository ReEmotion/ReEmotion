#pragma once

#include "reemotion/support/result.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <tuple>
#include <vector>

namespace reemotion::runtime {
struct RpcWrite {
  std::uint32_t address{};
  std::vector<std::byte> bytes;
};
struct RpcRequest {
  std::uint32_t method{}, receive_address{}, receive_size{};
  std::vector<std::byte> arguments;
  std::uint64_t sequence{};
};
struct RpcReply {
  std::vector<std::byte> result;
  std::vector<RpcWrite> writes;
  bool pending{};
  // Optional header-only SIF command, delivered after the ordinary RPC_END.
  // FileIO 2200+ uses this to run its real EE completion handler.
  std::uint32_t completion_command{};
};
using RpcHandler = Result<RpcReply> (*)(void *, const RpcRequest &);
struct RpcBinding {
  std::uint32_t id{};
  std::uint64_t generation{};
};
struct RpcSubscription {
  RpcBinding binding;
  bool active{};
};

// A service's presence in this compile-time catalogue is capability, not an
// implicit boot or registration. Specializations expose a static invoke().
template <std::uint32_t Id> struct RpcService;
template <std::uint32_t... Ids> struct RpcServiceList {};

// Confined to the execution owner. Request data is owned, while handler owners
// must remain alive until reset/unregistration and all accepted calls finish.
class RpcRegistry {
public:
  RpcSubscription subscribe(std::uint32_t id, void *owner, RpcHandler handler);
  // An explicit startup fallback can be superseded by the first real provider.
  // Ordinary subscriptions retain first-active-wins behavior.
  RpcSubscription subscribe_fallback(std::uint32_t id, void *owner,
                                     RpcHandler handler);
  bool unsubscribe(const RpcSubscription &);
  [[nodiscard]] Result<RpcBinding> bind(std::uint32_t id) const;
  [[nodiscard]] Result<RpcReply> call(RpcBinding, const RpcRequest &);
  void reset() noexcept;
  std::size_t size() const noexcept { return services_.size(); }

  template <std::uint32_t Id, class Owner>
  RpcSubscription subscribe(Owner &owner) {
    return subscribe(Id, &owner, [](void *p, const RpcRequest &request) {
      return RpcService<Id>::invoke(*static_cast<Owner *>(p), request);
    });
  }
  template <std::uint32_t... Ids, class Owner>
  auto subscribe(Owner &owner, RpcServiceList<Ids...>) {
    return std::array<RpcSubscription, sizeof...(Ids)>{
        subscribe<Ids>(owner)...};
  }
  template <std::uint32_t... Ids, class Owner>
  auto subscribe_fallback(Owner &owner, RpcServiceList<Ids...>) {
    return std::array<RpcSubscription, sizeof...(Ids)>{
        subscribe_fallback(Ids, &owner, [](void *p, const RpcRequest &request) {
          return RpcService<Ids>::invoke(*static_cast<Owner *>(p), request);
        })...};
  }

private:
  struct Service {
    std::uint64_t generation;
    void *owner;
    RpcHandler handler;
    bool fallback{};
  };
  RpcSubscription subscribe_impl(std::uint32_t, void *, RpcHandler, bool);
  std::map<std::uint32_t, Service> services_;
  std::uint64_t generation_{};
  bool invoking_{};
};
} // namespace reemotion::runtime
