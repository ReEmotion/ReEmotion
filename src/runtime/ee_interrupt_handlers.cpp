#include "ee_interrupt_handlers.hpp"
#include <algorithm>

namespace reemotion::runtime::detail {
std::int32_t EeInterruptHandlers::add(std::uint32_t cause,
                                      std::uint32_t address, std::uint32_t next,
                                      std::uint32_t argument,
                                      std::uint32_t gp) {
  if (!admits(cause) || !address || (address & 3) || generation_ == UINT64_MAX)
    return -1;
  auto &queue = order_[cause];
  auto position = queue.end();
  if (!next)
    position = queue.begin();
  else if (next != UINT32_MAX) {
    position = std::find(queue.begin(), queue.end(), next);
    if (position == queue.end())
      return -1;
  }
  for (std::uint32_t id = 1; id < handlers_.size(); ++id) {
    if (handlers_[id].id)
      continue;
    queue.insert(position, id);
    handlers_[id] = {id, cause, address, argument, gp, ++generation_};
    return id;
  }
  return -1;
}
std::int32_t EeInterruptHandlers::remove(std::uint32_t cause,
                                         std::uint32_t id) {
  if (!admits(cause) || !id || id >= handlers_.size() || !handlers_[id].id ||
      handlers_[id].cause != cause)
    return -1;
  auto &queue = order_[cause];
  queue.erase(std::find(queue.begin(), queue.end(), id));
  handlers_[id] = {};
  return queue.size();
}
std::vector<EeInterruptHandler>
EeInterruptHandlers::snapshot(std::uint32_t cause) const {
  std::vector<EeInterruptHandler> result;
  if (admits(cause))
    for (const auto id : order_[cause])
      result.push_back(handlers_[id]);
  return result;
}
} // namespace reemotion::runtime::detail
