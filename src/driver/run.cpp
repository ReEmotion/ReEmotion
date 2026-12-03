#include "reemotion/driver/run.hpp"
#include "reemotion/host/application.hpp"
#include "reemotion/runtime/serial_runtime.hpp"
#include "reemotion/support/file_io.hpp"
#include "reemotion/support/logger.hpp"
#include <optional>
#include <ostream>
namespace reemotion::driver {
int run_package(const runtime::LaunchConfig &config, std::ostream &output,
                std::ostream &diagnostics) {
  const auto &input_path = config.package_path();
  support::log(support::LogLevel::info, "runtime", "Running {}",
               input_path.string());
  std::unique_ptr<host::Application> application;
  if (config.window().enabled) {
    auto created = host::Application::create(config.window());
    if (!created) {
      diagnostics << "host: " << created.error().message << '\n';
      return 1;
    }
    application = std::move(*created);
    if (input_path.empty()) {
      std::stop_callback cancellation(config.execution().stop,
                                      [&] { application->request_stop(); });
      auto loop = application->run();
      if (!loop) {
        diagnostics << "host: " << loop.error().message << '\n';
        return 1;
      }
      return 0;
    }
  }
  auto bytes = support::file_io::read(input_path);
  if (!bytes) {
    diagnostics << "io: " << bytes.error().message << '\n';
    return 1;
  }
  auto execution = config.execution();
  execution.data_directory = config.data_directory();
  std::optional<Result<runtime::SerialResult, runtime::SerialError>> completed;
  if (application) {
    if (execution.control) {
      auto bound = application->bind_execution_control(*execution.control);
      if (!bound) {
        diagnostics << "host: " << bound.error().message << '\n';
        return 1;
      }
    } else
      execution.control = &application->execution_control();
    if (config.window().audio && !execution.audio)
      execution.audio = application->enable_audio();
    if (config.window().graphics) {
      auto graphics = application->enable_graphics();
      if (!graphics) {
        diagnostics << "gs: " << graphics.error().message << '\n';
        return 1;
      }
      execution.graphics = *graphics;
    }
    // Preserve cancellation selected by library callers as well as window
    // close. The callback is removed before the application can be destroyed.
    std::stop_callback external_stop(execution.stop,
                                     [&] { application->request_stop(); });
    struct Task {
      std::span<const std::byte> bytes;
      runtime::SerialOptions &options;
      decltype(completed) &result;
      static void execute(void *opaque, const host::ExecutionContext &context) {
        auto &task = *static_cast<Task *>(opaque);
        task.options.stop = context.stop;
        if (!task.options.pad_input.sample)
          task.options.pad_input = {
              &context, [](const void *owner) noexcept {
                return static_cast<const host::ExecutionContext *>(owner)
                    ->pad_input();
              }};
        auto posted =
            context.scheduler.post(runtime::execute_serial_package_task(
                task.bytes, task.options, context.scheduler, task.result));
        if (!posted)
          task.result.emplace(failure(
              runtime::SerialError{context.stop.stop_requested()
                                       ? runtime::SerialErrorKind::stopped
                                       : runtime::SerialErrorKind::execution,
                                   posted.error().message}));
      }
    } task{*bytes, execution, completed};
    auto loop = application->run({&task, Task::execute});
    if (!loop) {
      diagnostics << "host: " << loop.error().message << '\n';
      return 1;
    }
  } else {
    completed.emplace(runtime::execute_serial_package(*bytes, execution));
  }
  auto &result = *completed;
  if (!result) {
    if (application &&
        result.error().kind == runtime::SerialErrorKind::stopped) {
      output.write(result.error().output.data(),
                   static_cast<std::streamsize>(result.error().output.size()));
      output.flush();
      if (!output) {
        diagnostics << "io: Cannot write serial output\n";
        return 1;
      }
      support::log(support::LogLevel::info, "runtime",
                   "Execution cancelled; resources released");
      return 0;
    }
    diagnostics << "runtime: " << result.error().message << '\n';
    return 1;
  }
  // Instance mappings have already been released. Publish ordered serial bytes
  // outside MMIO so host-output failure cannot report a post-effect MMIO error.
  output.write(result->output.data(),
               static_cast<std::streamsize>(result->output.size()));
  output.flush();
  if (!output) {
    diagnostics << "io: Cannot write serial output\n";
    return 1;
  }
  support::log(support::LogLevel::info, "runtime",
               "Execution resources released; exit_code={}", result->exit_code);
  return static_cast<std::uint32_t>(result->exit_code) & 255U;
}

} // namespace reemotion::driver
