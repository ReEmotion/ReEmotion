// GS manual v6: page/block/column bit permutations. Addresses are in bits;
// nibble and high-index modes must not lose their sub-byte position.
uint gs_bits(uint p) {
  if (p == 0x14u || p == 0x24u || p == 0x2cu) return 4u;
  if (p == 0x13u || p == 0x1bu) return 8u;
  if (p == 1u || p == 0x31u) return 24u;
  if (p == 2u || p == 10u || p == 0x32u || p == 0x3au) return 16u;
  return 32u;
}
uint gs_mask(uint bits) { return bits == 32u ? 0xffffffffu : (1u << bits) - 1u; }
uvec3 gs_location(uint p, uint base, uint width, uvec2 q) {
  uint x = q.x, y = q.y, address, shift = 0u;
  uint bx, by, block, element;
  if (p == 0x13u || p == 0x14u) {
    uint ph = p == 0x13u ? 64u : 128u;
    bx = (x & 127u) / (p == 0x13u ? 16u : 32u);
    by = (y & (ph - 1u)) / 16u;
    if (p == 0x13u) {
      block = (bx & 1u) | ((by & 1u) << 1u) | ((bx & 2u) << 1u) |
              ((by & 2u) << 2u) | ((bx & 4u) << 2u);
      element = ((x & 1u) << 2u) | ((x & 2u) << 3u) |
                (((x >> 2u ^ y >> 1u ^ y >> 2u) & 1u) << 5u) |
                ((x & 8u) >> 2u) | ((y & 1u) << 3u) | ((y & 2u) >> 1u) |
                ((y & 4u) << 4u) | ((y & 8u) << 4u);
    } else {
      block = ((bx & 1u) << 1u) | (by & 1u) | ((by & 2u) << 1u) |
              ((bx & 2u) << 2u) | ((by & 4u) << 2u);
      element = ((x & 1u) << 3u) | ((x & 2u) << 4u) |
                (((x >> 2u ^ y >> 1u ^ y >> 2u) & 1u) << 6u) |
                ((x & 24u) >> 2u) | ((y & 1u) << 4u) | ((y & 2u) >> 1u) |
                ((y & 12u) << 5u);
      shift = (element & 1u) * 4u;
      element >>= 1u;
    }
    address = base + ((y / ph) * (width / 128u) + x / 128u) * 8192u + block * 256u + element;
  } else if (gs_bits(p) == 16u) {
    bx = (x & 63u) / 16u; by = (y & 63u) / 8u;
    block = ((bx & 1u) << 1u) | (by & 1u);
    if (p == 10u || p == 0x3au)
      block |= ((by & 2u) << 2u) | (by & 4u) | ((bx & 2u) << 3u);
    else
      block |= ((by & 2u) << 1u) | ((bx & 2u) << 2u) | ((by & 4u) << 2u);
    element = ((x & 1u) << 1u) | ((x & 6u) << 2u) | ((x & 8u) >> 3u) | ((y & 1u) << 2u);
    address = base + ((y / 64u) * (width / 64u) + x / 64u) * 8192u + block * 256u + ((y & 7u) / 2u) * 64u + element * 2u;
  } else {
    bx = (x & 63u) / 8u; by = (y & 31u) / 8u;
    block = (bx & 1u) | ((by & 1u) << 1u) | ((bx & 2u) << 1u) |
            ((by & 2u) << 2u) | ((bx & 4u) << 2u);
    element = (x & 1u) | ((x & 6u) << 1u) | ((y & 1u) << 1u);
    address = base + ((y / 32u) * (width / 64u) + x / 64u) * 8192u + block * 256u + ((y & 7u) / 2u) * 64u + element * 4u;
    if (p == 0x1bu || p == 0x24u || p == 0x2cu) {
      address += 3u;
      shift = p == 0x2cu ? 4u : 0u;
    }
  }
  if (p >= 0x30u) address ^= 0x1800u;
  return uvec3((address & 0x3fffffu) / 4u, (address & 3u) * 8u + shift, gs_bits(p));
}
uint gs_rgba16(uint v) {
  return ((v & 31u) << 3u) | ((v & 0x3e0u) << 6u) |
         ((v & 0x7c00u) << 9u) | ((v & 0x8000u) << 16u);
}
