#pragma once
#include "reemotion/interpreter/ee_interpreter.hpp"
#include "reemotion/runtime/audio.hpp"
#include "reemotion/runtime/ee_clock.hpp"
#include "reemotion/runtime/ee_code_capture.hpp"
#include "reemotion/runtime/ee_devices.hpp"
#include "reemotion/runtime/ee_threads.hpp"
#include "reemotion/runtime/execution_control.hpp"
#include "reemotion/runtime/iop_runtime.hpp"
#include "reemotion/support/binary_profiling.hpp"
#include "reemotion/support/coroutine/scheduler.hpp"
#include "reemotion/support/result.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace reemotion::runtime {
enum class SerialErrorKind { package, unsupported, memory, execution, stopped };
struct SerialError {
  SerialErrorKind kind;
  std::string message;
  // Committed output remains available after cooperative host cancellation.
  std::string output{};
};
struct SerialResult {
  std::int32_t exit_code{};
  std::string output;
  ReEmotionEeContextV1 context{};
  std::uint64_t status_reads{}, transmitted_bytes{}, interpreted_retired{};
  bool used_interpreter{};
  std::uint64_t vu_starts{}, vu_retired{}, vu_native_blocks{},
      vu_interpreted_blocks{};
  EeClockStats clock{};
  ReEmotionCop0StateV1 cop0{};
  std::uint32_t mapping_stage{};
  EeThreadStats threads{};
  IopStats iop{};
  std::uint64_t vu1_starts{}, vu1_retired{}, vu1_native_blocks{},
      vu1_interpreted_blocks{};
  // Count actual wrapper entries, not static catalogue records. Overlay
  // entries use an image identity different from the startup image.
  std::uint64_t ee_native_entries{}, ee_overlay_native_entries{};
  std::optional<EeCodeCaptureStats> code_capture;
};
// Auto selects available native code and permits interpreter fallback.
// Interpreter bypasses native EE, IOP and VU entries for diagnostics.
enum class SerialEngine : std::uint8_t { automatic, interpreter };
struct SerialOptions {
  SerialEngine engine = SerialEngine::automatic;
  interpreter::RunOptions interpreter;
  // Explicit caller startup binding; materialization does not imply CU1
  // enabled.
  interpreter::Cop1Access cop1 = interpreter::Cop1Access::unknown;
  interpreter::Cop2Access cop2 = interpreter::Cop2Access::unknown;
  std::uint64_t vu_pair_limit{}; // Optional diagnostic only; zero is unlimited.
  EeClockOptions clock{};
  profiling::BinaryOptions profiling_output{};
  // Borrowed deterministic host binding; optional and valid through execution.
  const EeClockHost *clock_host{};
  // Optional shared owner-local source. Otherwise each execution owns one.
  ClockSource *clock_source{};
  // Optional single-session pause control, borrowed through task completion.
  ExecutionControl *control{};
  // Optional serialized peer; owner and callbacks remain valid through return.
  Sif1Receiver sif1{};
  // Selected raster clock, not inferred from host pacing or an unimplemented
  // GS.
  EeHsyncClock hsync{};
  // Copied by the scheduler and installed only by guest SetupThread. Strings
  // include any desired argv[0]; no package path or host pointer is
  // synthesized.
  std::vector<std::string> arguments{};
  // Optional device-only peer; borrowed through execution and disconnect.
  // The CLI leaves this unbound. It does not imply IOP execution or boot.
  const SifPeer *sif_peer{};
  // Explicit HLE-kernel/IRX peer. Mutually exclusive with borrowed SIF peers.
  bool iop_services{};
  std::filesystem::path data_directory;
  std::filesystem::path
      iso_path; // Optional read-only media for product IOP services.
  // Mandatory EE evidence. LaunchConfig selects package-parent/ee;
  // direct byte-package callers default to cwd/ee. There is no disable
  // flag.
  EeCodeCaptureOptions code_capture;
  // Host cancellation only. Observed at existing clock/service boundaries;
  // never interrupts native frames or authorizes cross-thread guest access.
  std::stop_token stop;
  std::shared_ptr<AudioBuffer> audio;
  gs::Port graphics{}; // Borrowed through execution; device-only EE endpoint.
  PadInputSource pad_input{}; // Optional first controller; sampled on EE only.
};
// Host-package startup prefers native and continues Dispatch from current
// executable guest bytes. Forced interpretation uses the same real providers.
// All instance mappings are released before returning; pending recovery is
// absent.
[[nodiscard]] Result<SerialResult, SerialError>
execute_serial_package(std::span<const std::byte> package,
                       const SerialOptions & = {});
// The result slot and borrowed inputs outlive this task and its child work.
// Scheduler owns execution; business results remain outside the scheduler.
[[nodiscard]] support::coroutine::Task execute_serial_package_task(
    std::span<const std::byte> package, const SerialOptions &,
    support::coroutine::Scheduler &,
    std::optional<Result<SerialResult, SerialError>> &result);
// Explicit canonical-IR execution, independent of the original PS2 ELF or LLVM.
// The Runtime startup loader itself continues to accept only host packages.
[[nodiscard]] Result<SerialResult, SerialError>
execute_serial_ir(ir::Module module, const interpreter::RunOptions & = {},
                  interpreter::Cop1Access = interpreter::Cop1Access::unknown,
                  interpreter::Cop2Access = interpreter::Cop2Access::unknown,
                  Sif1Receiver = {}, EeHsyncClock = {},
                  std::span<const std::string> arguments = {},
                  const SifPeer *sif_peer = nullptr);
} // namespace reemotion::runtime
