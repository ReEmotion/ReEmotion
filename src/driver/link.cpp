#include "reemotion/driver/link.hpp"
#include "reemotion/aot/ee_program.hpp"
#include "reemotion/aot/host_linker.hpp"
#include "reemotion/loader/host_loader.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/support/ee_code_capture.hpp"
#include "reemotion/support/file_io.hpp"
#include "reemotion/support/logger.hpp"
#include <algorithm>
#include <ostream>
#include <set>
#include <sstream>
namespace reemotion::driver {
int link_object(const std::filesystem::path &input_path,
                const std::filesystem::path &output_path,
                std::ostream &diagnostics) {
  support::log(support::LogLevel::info, "link", "Linking {} into {}",
               input_path.string(), output_path.string());
  if (support::file_io::aliases(input_path, output_path)) {
    diagnostics << "Output must not replace the input object\n";
    return 1;
  }
  std::vector<std::vector<std::byte>> storage;
  std::error_code ec;
  if (std::filesystem::is_directory(input_path, ec)) {
    if (support::file_io::aliases(input_path / "objects.list", output_path)) {
      diagnostics << "Output must not replace the object-set manifest\n";
      return 1;
    }
    auto manifest = support::file_io::read(input_path / "objects.list");
    if (!manifest) {
      diagnostics << manifest.error().message << '\n';
      return 1;
    }
    std::istringstream list(std::string(
        reinterpret_cast<const char *>(manifest->data()), manifest->size()));
    std::string line;
    if (!std::getline(list, line) || line != "REEMOTION-OBJECTS-1") {
      diagnostics << "Invalid object-set manifest\n";
      return 1;
    }
    std::set<std::string> names;
    std::size_t total = 0;
    while (std::getline(list, line)) {
      if (line.empty() || line == "." || line == ".." ||
          line.find_first_of("/\\\r") != std::string::npos ||
          line.find('\0') != std::string::npos || !names.insert(line).second ||
          names.size() > 65535) {
        diagnostics << "Invalid object-set member\n";
        return 1;
      }
      auto path = input_path / line;
      if (support::file_io::aliases(path, output_path)) {
        diagnostics << "Output must not replace an input object\n";
        return 1;
      }
      auto input = support::file_io::read(path);
      if (!input) {
        diagnostics << input.error().message << '\n';
        return 1;
      }
      if (input->size() > aot::max_host_file_bytes - total) {
        diagnostics << "Combined objects exceed 256 MiB\n";
        return 1;
      }
      total += input->size();
      storage.push_back(std::move(*input));
    }
  } else {
    auto input = support::file_io::read(input_path);
    if (!input) {
      diagnostics << "io: " << input.error().message << '\n';
      return 1;
    }
    storage.push_back(std::move(*input));
  }
  std::vector<std::span<const std::byte>> inputs;
  for (const auto &bytes : storage)
    inputs.emplace_back(bytes);
  auto linked = reemotion::aot::link_objects(inputs);
  if (!linked) {
    const auto &e = linked.error();
    diagnostics << reemotion::aot::link_error_name(e.kind) << " at file offset "
                << e.offset;
    if (!e.symbol.empty())
      diagnostics << " (" << e.symbol << ")";
    diagnostics << ": " << e.message << '\n';
    return 1;
  }
  auto written = support::file_io::publish(output_path, *linked);
  if (!written) {
    diagnostics << "io: " << written.error().message << '\n';
    return 1;
  }
  // Only a published, load-validated ELF can consume captured source. Matching
  // every recorded root/length/hash proves that the file is fully represented.
  auto package = runtime::load_host_package(
      *linked,
      {reemotion_mmio_read_v1, reemotion_mmio_write_v1, reemotion_ee_clock_v2},
      runtime::default_hle_exports(),
      {reemotion_vu0_start_v1, reemotion_vu0_control_read_v1,
       reemotion_vu0_control_write_v1, reemotion_vu0_vector_read_v1,
       reemotion_vu0_vector_write_v1, reemotion_vu0_macro_v1});
  if (package && package->guest_image().elf_hash) {
    const auto &guest = package->guest_image();
    std::set<std::filesystem::path> capture_paths;
    std::vector<std::filesystem::path> directories{output_path.parent_path(),
                                                   input_path.parent_path()};
    if (std::filesystem::is_directory(input_path, ec))
      directories.push_back(input_path);
    for (auto directory : directories) {
      if (directory.empty())
        directory = ".";
      auto paths = aot::find_ee_code_captures(directory, *guest.elf_hash);
      if (!paths) {
        diagnostics << paths.error().message << '\n';
        return 1;
      }
      capture_paths.insert(paths->begin(), paths->end());
    }
    std::uint32_t removed = 0, pruned = 0;
    for (const auto &path : capture_paths) {
      auto lock = support::file_io::DirectoryLock::acquire(path.parent_path());
      if (!lock) {
        diagnostics << lock.error().message << '\n';
        return 1;
      }
      if (!std::filesystem::exists(path, ec) && !ec)
        continue;
      auto data = support::file_io::read(path);
      if (!data) {
        diagnostics << data.error().message << '\n';
        return 1;
      }
      auto file = support::parse_ee_code_file(*data);
      if (!file) {
        diagnostics << file.error().message << '\n';
        return 1;
      }
      const auto count = file->origins.size();
      std::erase_if(file->origins, [&](const auto &origin) {
        if (origin.elf_hash != guest.elf_hash ||
            origin.startup_entry != guest.entry_pc ||
            origin.semantic_profile != guest.semantic_profile_id ||
            origin.timing_profile != guest.timing_profile_id ||
            origin.mapping_identity != runtime::mapping_identity(guest.mapping))
          return false;
        if (origin.stage >= guest.mapping.stages.size())
          return false;
        const auto &ranges = guest.mapping.stages[origin.stage].ranges;
        if (!std::any_of(ranges.begin(), ranges.end(), [&](const auto &r) {
              return r.bank == origin.bank && (r.flags & 1) &&
                     origin.pc >= r.address &&
                     std::uint64_t(origin.pc - r.address) +
                             file->bytes.size() <=
                         r.length &&
                     r.offset + (origin.pc - r.address) == origin.offset;
            }))
          return false;
        return std::any_of(
            package->ee_blocks().begin(), package->ee_blocks().end(),
            [&](const auto &block) {
              return ((block.relative && block.pc == 0) ||
                      (!block.relative && block.pc == origin.pc)) &&
                     block.stage == origin.stage &&
                     block.source.size() == file->bytes.size() &&
                     support::memory_hash(block.source) == file->hash;
            });
      });
      if (file->origins.size() == count)
        continue;
      const auto fingerprint = support::memory_hash(*data);
      auto current = support::file_io::read(path);
      if (!current || current->size() != data->size() ||
          support::memory_hash(*current) != fingerprint)
        continue;
      if (file->origins.empty()) {
        if (!std::filesystem::remove(path, ec) || ec) {
          diagnostics << "ELF published, but EE code removal failed: "
                      << path.string() << '\n';
          return 1;
        }
        ++removed;
      } else {
        auto encoded = support::encode_ee_code_file(*file);
        if (!encoded) {
          diagnostics << encoded.error().message << '\n';
          return 1;
        }
        auto written = support::file_io::publish(path, *encoded);
        if (!written) {
          diagnostics << written.error().message << '\n';
          return 1;
        }
        ++pruned;
      }
    }
    if (pruned)
      diagnostics << "EE capture cleanup: " << pruned
                  << " shared files retain unprocessed origins\n";
    if (removed)
      diagnostics << "EE capture cleanup: " << removed
                  << " compiled files removed\n";
  }
  support::log(support::LogLevel::info, "link", "Host package ready; bytes={}",
               linked->size());
  return 0;
}

} // namespace reemotion::driver
