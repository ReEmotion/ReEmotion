#include "reemotion/runtime/launch_config.hpp"
#include "reemotion/runtime/ee_arguments.hpp"
#include "reemotion/support/file_io.hpp"

namespace reemotion::runtime {
namespace {
Result<std::filesystem::path> resolve(const std::filesystem::path &path) {
  if (path.empty() || path.native().find('\0') != std::string::npos)
    return failure(Error{std::make_error_code(std::errc::invalid_argument),
                         "Launch path must be nonempty and contain no NUL"});
  std::error_code ec;
  auto resolved = std::filesystem::absolute(path, ec);
  if (ec)
    return failure(Error{ec, "Cannot resolve launch path: " + path.string()});
  // Canonicalization preserves the actual meaning of symlink/.. components.
  resolved = std::filesystem::weakly_canonical(resolved, ec);
  if (ec)
    return failure(
        Error{ec, "Cannot canonicalize launch path: " + path.string()});
  return resolved;
}
} // namespace

Result<LaunchConfig> LaunchConfig::create(std::filesystem::path package,
                                          SerialOptions execution,
                                          std::filesystem::path data_directory,
                                          host::WindowOptions window) {
  if (window.enabled &&
      (!window.width || !window.height || window.width > 16384 ||
       window.height > 16384 || window.title.empty() ||
       window.title.find('\0') != std::string::npos))
    return failure(Error{std::make_error_code(std::errc::invalid_argument),
                         "Invalid SDL window options"});
  auto arguments = EeLaunchArguments::create(execution.arguments);
  if (!arguments)
    return failure(std::move(arguments).take_error());
  if (!execution.iso_path.empty()) {
    if (!execution.iop_services)
      return failure(Error{std::make_error_code(std::errc::invalid_argument),
                           "ISO media requires IOP services"});
    auto iso = resolve(execution.iso_path);
    if (!iso)
      return failure(iso.error());
    execution.iso_path = std::move(*iso);
  }
  // An empty package is an explicit window/input shell, not a synthetic guest.
  auto input = package.empty() && window.enabled
                   ? Result<std::filesystem::path>(std::filesystem::path{})
                   : resolve(package);
  if (!input)
    return failure(std::move(input).take_error());
  if (!package.empty()) {
    auto capture = resolve(execution.code_capture.directory.empty()
                               ? input->parent_path() / "ee"
                               : execution.code_capture.directory);
    if (!capture)
      return failure(capture.error());
    if (support::file_io::aliases(*capture, *input) ||
        (!execution.iso_path.empty() &&
         support::file_io::aliases(*capture, execution.iso_path)))
      return failure(
          Error{{}, "EE code capture must not replace a launch input"});
    execution.code_capture.directory = std::move(*capture);
  }
  auto data = resolve(data_directory);
  if (!data)
    return failure(std::move(data).take_error());
  LaunchConfig config(std::move(*input), std::move(execution), std::move(*data),
                      std::move(window));
  // A missing root is valid configuration, not a request to initialize storage.
  std::error_code ec;
  const auto status = std::filesystem::status(config.data_, ec);
  if (ec && ec != std::errc::no_such_file_or_directory)
    return failure(
        Error{ec, "Cannot inspect data directory: " + config.data_.string()});
  if (std::filesystem::exists(status) && !std::filesystem::is_directory(status))
    return failure(
        Error{std::make_error_code(std::errc::not_a_directory),
              "Data path is not a directory: " + config.data_.string()});
  return config;
}
} // namespace reemotion::runtime
