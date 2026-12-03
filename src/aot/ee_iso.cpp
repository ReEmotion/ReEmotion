#include "ee_program_input.hpp"
#include "reemotion/support/iso_image.hpp"
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <string_view>

namespace reemotion::aot::detail {
namespace {
ir::IrError error(std::uint64_t p, std::string message) {
  return {ir::IrErrorKind::malformed, p, std::move(message)};
}
std::string upper(std::string text) {
  for (auto &c : text)
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
  return text;
}
std::string trim(std::string text) {
  const auto first = text.find_first_not_of(" \t\r\n");
  return first == std::string::npos
             ? ""
             : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}
Result<std::string, ir::IrError> path_name(std::string name) {
  name = upper(trim(std::move(name)));
  std::replace(name.begin(), name.end(), '\\', '/');
  if (name.starts_with("CDROM0:"))
    name.erase(0, 7);
  else if (name.starts_with("CDROM:"))
    name.erase(0, 6);
  if (name.find(':') != std::string::npos)
    return failure(error(0, "Unsupported ISO boot device"));
  if (name.empty() || name.front() != '/')
    name.insert(name.begin(), '/');
  const auto version = name.find(';');
  if (version != std::string::npos) {
    if (name.find('/', version) != std::string::npos ||
        version + 1 == name.size() ||
        !std::all_of(name.begin() + version + 1, name.end(),
                     [](char c) { return c >= '0' && c <= '9'; }))
      return failure(error(0, "Invalid ISO file version"));
    name.resize(version);
  }
  std::size_t begin = 1;
  while (begin <= name.size()) {
    auto end = name.find('/', begin);
    if (end == std::string::npos)
      end = name.size();
    const auto part = std::string_view(name).substr(begin, end - begin);
    if (part.empty() || part == "." || part == ".." ||
        std::any_of(part.begin(), part.end(),
                    [](unsigned char c) { return c < 33 || c > 126; }))
      return failure(error(0, "Invalid ISO path component"));
    if (end == name.size())
      break;
    begin = end + 1;
  }
  return name;
}
class Iso {
public:
  Result<std::vector<EeInputFile>, ir::IrError>
  load(const std::filesystem::path &path) {
    auto opened = support::IsoImage::open(path);
    if (!opened)
      return failure(error(0, opened.error().message));
    const auto &iso = **opened;
    struct Directory {
      std::string name;
      support::IsoEntry entry;
    };
    auto root = iso.find("/");
    if (!root)
      return failure(error(0, root.error().message));
    std::vector<Directory> pending{{"", *root}};
    std::map<std::string, support::IsoEntry> files;
    std::set<std::pair<std::uint32_t, std::uint32_t>> visited;
    std::uint64_t directory_bytes = 0, entries = 0;
    for (std::size_t next = 0; next < pending.size(); ++next) {
      const auto dir = pending[next];
      if (!visited.emplace(dir.entry.lsn, dir.entry.size).second ||
          pending.size() > 4096 ||
          dir.entry.size > (16U << 20) - directory_bytes)
        return failure(error(0, "Repeated or excessive ISO directory tree"));
      directory_bytes += dir.entry.size;
      auto list = iso.list(dir.name.empty() ? "/" : dir.name);
      if (!list)
        return failure(error(0, list.error().message));
      for (const auto &entry : *list) {
        if (++entries > 65536)
          return failure(error(0, "Excessive ISO entries"));
        auto name = path_name(dir.name + "/" + entry.name);
        if (!name)
          return failure(name.error());
        if (entry.directory)
          pending.push_back({std::move(*name), entry});
        else if (!files.try_emplace(std::move(*name), entry).second)
          return failure(error(0, "Duplicate canonical ISO file path"));
      }
    }
    auto read = [&](const support::IsoEntry &entry, std::uint32_t limit)
        -> Result<std::vector<std::byte>, ir::IrError> {
      if (entry.size > limit)
        return failure(error(0, "ISO file exceeds byte budget"));
      std::vector<std::byte> bytes;
      bytes.reserve(entry.size);
      while (bytes.size() < entry.size) {
        auto part = iso.read_file(
            entry, bytes.size(),
            std::min<std::uint32_t>(1U << 20, entry.size - bytes.size()));
        if (!part || part->empty())
          return failure(
              error(0, part ? "Short ISO input" : part.error().message));
        bytes.insert(bytes.end(), part->begin(), part->end());
      }
      return bytes;
    };
    auto system = files.find("/SYSTEM.CNF");
    if (system == files.end())
      return failure(error(0, "Missing SYSTEM.CNF"));
    auto config = read(system->second, 65536);
    if (!config)
      return failure(config.error());
    const std::string text(reinterpret_cast<const char *>(config->data()),
                           config->size());
    std::optional<std::string> boot;
    for (std::size_t p = 0; p < text.size();) {
      auto end = text.find('\n', p);
      if (end == std::string::npos)
        end = text.size();
      const auto line = text.substr(p, end - p);
      const auto equal = line.find('=');
      if (equal != std::string::npos &&
          upper(trim(line.substr(0, equal))) == "BOOT2") {
        if (boot)
          return failure(error(0, "Duplicate BOOT2 setting"));
        auto name = path_name(line.substr(equal + 1));
        if (!name)
          return failure(name.error());
        boot = std::move(*name);
      }
      p = end + 1;
    }
    if (!boot || !files.contains(*boot))
      return failure(
          error(0, "SYSTEM.CNF does not identify an existing BOOT2 image"));
    std::vector<EeInputFile> result;
    std::uint64_t owned = 0;
    auto append =
        [&](const std::string &name,
            const support::IsoEntry &entry) -> Result<void, ir::IrError> {
      if (result.size() >= 256 || entry.size > ir::max_module_bytes - owned)
        return failure(
            error(0, "ISO EE collection exceeds image or byte budget"));
      auto bytes = read(entry, ir::max_module_bytes - owned);
      if (!bytes)
        return failure(bytes.error());
      owned += bytes->size();
      result.push_back({name, std::move(*bytes), {}, {}});
      return {};
    };
    auto added = append(*boot, files.find(*boot)->second);
    if (!added)
      return failure(added.error());
    for (const auto &[name, entry] : files) {
      if (name == *boot || entry.size < 4)
        continue;
      auto prefix = iso.read_file(entry, 0, 4);
      if (!prefix)
        return failure(error(0, prefix.error().message));
      if (std::memcmp(prefix->data(), "MWo3", 4))
        continue;
      added = append(name, entry);
      if (!added)
        return failure(added.error());
    }
    return result;
  }
};
} // namespace
Result<std::vector<EeInputFile>, ir::IrError>
read_iso_ee_files(const std::filesystem::path &path) {
  return Iso{}.load(path);
}
} // namespace reemotion::aot::detail
