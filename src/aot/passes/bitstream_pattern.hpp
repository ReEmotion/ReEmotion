#pragma once
#include <array>
#include <cstdint>
namespace reemotion::aot::detail {
// Complete position-independent scalar byte-reservoir refill idiom. The Pass
// also verifies decoded operands/branches; these are ISA words, never PC IDs.
inline constexpr std::array<std::uint32_t, 38> bitstream_refill_words{
    0x0080302dU, 0xdcc20000U, 0x8cc30010U, 0x00a21014U, 0x00651823U,
    0xfcc20000U, 0x2c640039U, 0x10800019U, 0xacc30010U, 0x8cc80024U,
    0x00a0482dU, 0xdcca0018U, 0x8cc5000cU, 0x24020038U, 0x8cc70010U,
    0x90a30000U, 0x00471023U, 0xdcc40000U, 0x00431814U, 0x24a50001U,
    0x00832025U, 0x00a8102bU, 0xfcc40000U, 0x14400003U, 0xacc5000cU,
    0x8cc20020U, 0xacc2000cU, 0x24e20008U, 0x2c430039U, 0x1460ffeeU,
    0xacc20010U, 0x10000004U, 0x0149102dU, 0xdcca0018U, 0x00a0482dU,
    0x0149102dU, 0x03e00008U, 0xfcc20018U};
} // namespace reemotion::aot::detail
