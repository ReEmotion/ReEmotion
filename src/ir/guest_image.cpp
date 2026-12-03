#include "reemotion/ir/ps2_ir.hpp"
#include "reemotion/ir/static_tlb.hpp"
namespace reemotion::ir {
Result<runtime::GuestImage, runtime::GuestImageError>
describe_guest_image(const Module &m) {
  runtime::GuestImage g;
  auto mapping = analyze_static_tlb(m);
  if (!mapping)
    return failure(runtime::GuestImageError{mapping.error().guest_pc,
                                            mapping.error().message});
  g.mapping = std::move(*mapping);
  g.id = m.id;
  g.entry_pc = m.entry_pc;
  g.semantic_profile_id = m.semantic_profile_id;
  g.timing_profile_id = m.timing_profile_id;
  g.required_features = m.required_features;
  g.bytes = m.image.bytes;
  g.elf_hash = m.image.elf_hash;
  for (const auto &r : m.image.regions) {
    if (r.installation != SourceInstallation::startup)
      return failure(runtime::GuestImageError{
          r.image_offset, "Only startup installation is supported by guest "
                          "initialization layout1"});
    g.regions.push_back({r.guest_start, r.physical_address, r.memory_size,
                         r.byte_count, r.image_offset, r.flags, r.alignment});
  }
  for (const auto &s : m.source_spans)
    g.dependencies.push_back({s.guest_start, s.byte_count, s.digest});
  auto checked = runtime::encode_guest_image(g);
  if (!checked)
    return failure(checked.error());
  return g;
}
} // namespace reemotion::ir
