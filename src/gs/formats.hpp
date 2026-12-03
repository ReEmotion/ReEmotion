#pragma once
#include <cstdint>

namespace reemotion::gs {
constexpr bool depth_format(unsigned psm) {
  return psm == 0x30 || psm == 0x31 || psm == 0x32 || psm == 0x3a;
}
constexpr bool half_format(unsigned psm) {
  return psm == 2 || psm == 0x0a || psm == 0x32 || psm == 0x3a;
}
constexpr bool index8_format(unsigned psm) {
  return psm == 0x13 || psm == 0x1b;
}
constexpr bool index4_format(unsigned psm) {
  return psm == 0x14 || psm == 0x24 || psm == 0x2c;
}
constexpr bool index_format(unsigned psm) {
  return index8_format(psm) || index4_format(psm);
}
constexpr bool color_format(unsigned psm) {
  return psm == 0 || psm == 1 || psm == 2 || psm == 10;
}
constexpr bool frame_format(unsigned psm) {
  return color_format(psm) || depth_format(psm);
}
constexpr unsigned color_kind(unsigned psm) {
  return (psm & 15) == 10 ? 2 : (psm & 15);
}
constexpr unsigned transfer_bits(unsigned psm) {
  return index4_format(psm)        ? 4
         : index8_format(psm)      ? 8
         : psm == 1 || psm == 0x31 ? 24
         : half_format(psm)        ? 16
                                   : 32;
}
constexpr bool upload_format(unsigned psm) {
  return psm == 0 || psm == 1 || psm == 2 || psm == 0x0a || depth_format(psm) ||
         index_format(psm);
}
constexpr unsigned page_width(unsigned psm) {
  return psm == 0x13 || psm == 0x14 ? 128 : 64;
}
constexpr unsigned page_height(unsigned psm) {
  return psm == 0x14 ? 128 : psm == 0x13 || half_format(psm) ? 64 : 32;
}
constexpr unsigned source_lanes(unsigned psm) {
  return psm == 0x1b               ? 0xc0
         : psm == 0x24             ? 0x40
         : psm == 0x2c             ? 0x80
         : psm == 1 || psm == 0x31 ? 0x3f
                                   : 0xff;
}
constexpr unsigned pixel_bytes(unsigned psm) {
  return psm == 1 || psm == 0x31 ? 3 : half_format(psm) ? 2 : 4;
}
constexpr std::uint32_t depth_mask(unsigned psm) {
  return psm == 0x31 ? 0xffffffu : half_format(psm) ? 0xffffu : 0xffffffffu;
}
} // namespace reemotion::gs
