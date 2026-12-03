#include "reemotion/runtime/rpc_registry.hpp"
#include <limits>

namespace reemotion::runtime {
namespace {
Error error(std::errc code, const char *message) {
  return {std::make_error_code(code), message};
}
} // namespace
RpcSubscription RpcRegistry::subscribe(std::uint32_t id, void *owner,
                                       RpcHandler handler) {
  return subscribe_impl(id, owner, handler, false);
}
RpcSubscription RpcRegistry::subscribe_fallback(std::uint32_t id, void *owner,
                                                RpcHandler handler) {
  return subscribe_impl(id, owner, handler, true);
}
RpcSubscription RpcRegistry::subscribe_impl(std::uint32_t id, void *owner,
                                            RpcHandler handler, bool fallback) {
  auto found = services_.find(id);
  if (found != services_.end() && (!found->second.fallback || fallback))
    return {{id, found->second.generation}, false};
  if (!handler || invoking_ || generation_ == UINT64_MAX)
    return {{id, 0}, false};
  const auto generation = ++generation_;
  services_.insert_or_assign(id, Service{generation, owner, handler, fallback});
  return {{id, generation}, true};
}
bool RpcRegistry::unsubscribe(const RpcSubscription &subscription) {
  if (!subscription.active || invoking_)
    return false;
  const auto it = services_.find(subscription.binding.id);
  if (it == services_.end() ||
      it->second.generation != subscription.binding.generation)
    return false;
  services_.erase(it);
  return true;
}
Result<RpcBinding> RpcRegistry::bind(std::uint32_t id) const {
  const auto found = services_.find(id);
  if (found == services_.end())
    return failure(
        error(std::errc::no_such_device, "RPC service is not registered"));
  return RpcBinding{id, found->second.generation};
}
Result<RpcReply> RpcRegistry::call(RpcBinding binding,
                                   const RpcRequest &request) {
  const auto found = services_.find(binding.id);
  if (found == services_.end() ||
      found->second.generation != binding.generation)
    return failure(error(std::errc::state_not_recoverable,
                         "RPC binding is no longer valid"));
  if (invoking_)
    return failure(error(std::errc::operation_in_progress,
                         "Recursive RPC dispatch is forbidden"));
  // A handler cannot replace its own entry while this borrowed call is live.
  invoking_ = true;
  auto reply = found->second.handler(found->second.owner, request);
  invoking_ = false;
  return reply;
}
void RpcRegistry::reset() noexcept {
  if (!invoking_)
    services_.clear();
  // Never reuse generation numbers: bindings from before reset stay invalid.
}
} // namespace reemotion::runtime
