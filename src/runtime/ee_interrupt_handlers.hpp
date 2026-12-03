#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace reemotion::runtime::detail {
struct EeInterruptHandler {
  std::uint32_t id{}, cause{}, address{}, argument{}, gp{};
  std::uint64_t generation{};
  bool operator==(const EeInterruptHandler &) const = default;
};
// Each controller owns its own IDs and ordered queues. Registration captures
// scalar callback arguments only; it does not enter or retain a guest CPU.
class EeInterruptHandlers {
  std::uint32_t causes_;
  std::uint64_t generation_{};
  std::array<EeInterruptHandler, 129> handlers_{};
  std::array<std::vector<std::uint32_t>, 16> order_;
  bool admits(std::uint32_t cause) const {
    return cause < order_.size() && (causes_ & (1u << cause));
  }

protected:
  explicit EeInterruptHandlers(std::uint32_t causes) : causes_(causes) {}

public:
  // The caller has already checked executable-region/mapping admission.
  std::int32_t add(std::uint32_t cause, std::uint32_t address,
                   std::uint32_t next, std::uint32_t argument,
                   std::uint32_t gp);
  std::int32_t remove(std::uint32_t cause, std::uint32_t id);
  std::vector<EeInterruptHandler> snapshot(std::uint32_t cause) const;
  bool contains(const EeInterruptHandler &h) const {
    return h.id && h.id < handlers_.size() && handlers_[h.id] == h;
  }
};
} // namespace reemotion::runtime::detail
