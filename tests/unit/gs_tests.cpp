#include "../support/audio_wave.hpp"
#include "event_wake.hpp"
#include "gs_task.hpp"
#include "gs_test_support.hpp"
#include "reemotion/host/application.hpp"
#include "reemotion/support/binary_profiling.hpp"
#include "reemotion/support/latest_snapshot.hpp"
#include "reemotion/support/logger.hpp"
#include "reemotion/support/profiling.hpp"
#include <SDL.h>
#include <charconv>
#include <sstream>

TEST_CASE("GS private window resource rotation and resize" *
          doctest::skip(std::getenv("REEMOTION_TEST_GS_WINDOW") == nullptr)) {
  REQUIRE(SDL_InitSubSystem(SDL_INIT_VIDEO) == 0);
  struct Video {
    SDL_Window *window{};
    ~Video() {
      if (window)
        SDL_DestroyWindow(window);
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
  } video;
  video.window =
      SDL_CreateWindow("GS isolated rotation regression", 0, 0, 320, 240,
                       SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
  REQUIRE_MESSAGE(video.window, SDL_GetError());
  auto renderer = gs::VulkanRenderer::create(video.window);
  REQUIRE_MESSAGE(bool(renderer), (renderer ? "" : renderer.error().message));
  gs::Draw d;
  d.count = 6;
  d.frame = 1ULL << 16;
  d.scissor_w = 64;
  d.scissor_h = 32;
  d.vertices = {gs::Vertex{0, 0}, gs::Vertex{64, 0},  gs::Vertex{64, 32},
                gs::Vertex{0, 0}, gs::Vertex{64, 32}, gs::Vertex{0, 32}};
  gs::Scanout scan;
  scan.pmode = 1 | 32 | (255ULL << 8);
  scan.dispfb[0] = 1ULL << 9;
  scan.display[0] = (63ULL << 32) | (31ULL << 44);
  for (unsigned i = 0; i < 24; ++i) {
    SDL_PumpEvents();
    if (i == 8)
      SDL_SetWindowSize(video.window, 640, 360);
    if (i == 16) {
      SDL_HideWindow(video.window);
      SDL_ShowWindow(video.window);
      SDL_SetWindowSize(video.window, 400, 300);
    }
    for (auto &v : d.vertices)
      v.color = 0x80000000 | (i + 1);
    REQUIRE((*renderer)->draw(d));
    REQUIRE_MESSAGE((*renderer)->present(scan), (*renderer)->error());
  }
  REQUIRE((*renderer)->finish());
  auto pixels = (*renderer)->readback();
  REQUIRE(pixels);
  REQUIRE(pixels->size() == 64 * 32);
  for (auto p : *pixels)
    CHECK(p == 0xff000018);
}

namespace {
// SDL2 SDL_test_font.c is public domain. These literal rows are an independent
// expected image, not a readback-derived golden or a call to the GS swizzler.
constexpr std::array<std::array<unsigned char, 8>, 16> glyphs{{
    {{0x33, 0x33, 0x33, 0x3f, 0x33, 0x33, 0x33, 0x0}}, // H
    {{0x0, 0x0, 0x1e, 0x33, 0x3f, 0x3, 0x1e, 0x0}},    // e
    {{0xe, 0xc, 0xc, 0xc, 0xc, 0xc, 0x1e, 0x0}},       // l
    {{0xe, 0xc, 0xc, 0xc, 0xc, 0xc, 0x1e, 0x0}},       // l
    {{0x0, 0x0, 0x1e, 0x33, 0x33, 0x33, 0x1e, 0x0}},   // o
    {{0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0}},        //
    {{0x3f, 0x66, 0x66, 0x3e, 0x36, 0x66, 0x67, 0x0}}, // R
    {{0x0, 0x0, 0x1e, 0x33, 0x3f, 0x3, 0x1e, 0x0}},    // e
    {{0x7f, 0x46, 0x16, 0x1e, 0x16, 0x46, 0x7f, 0x0}}, // E
    {{0x0, 0x0, 0x33, 0x7f, 0x7f, 0x6b, 0x63, 0x0}},   // m
    {{0x0, 0x0, 0x1e, 0x33, 0x33, 0x33, 0x1e, 0x0}},   // o
    {{0x8, 0xc, 0x3e, 0xc, 0xc, 0x2c, 0x18, 0x0}},     // t
    {{0xc, 0x0, 0xe, 0xc, 0xc, 0xc, 0x1e, 0x0}},       // i
    {{0x0, 0x0, 0x1e, 0x33, 0x33, 0x33, 0x1e, 0x0}},   // o
    {{0x0, 0x0, 0x1f, 0x33, 0x33, 0x33, 0x33, 0x0}},   // n
    {{0x18, 0x3c, 0x3c, 0x18, 0x18, 0x0, 0x18, 0x0}},  // !
}};
bool expected_hello(std::span<const std::uint32_t> pixels, unsigned width,
                    unsigned height) {
  if (width != 640 || height != 448 || pixels.size() != 640 * 448)
    return false;
  for (unsigned y = 0; y < height; ++y)
    for (unsigned x = 0; x < width; ++x) {
      bool ink = false;
      if (x >= 192 && x < 448 && y >= 216 && y < 232) {
        const unsigned gx = (x - 192) / 2, gy = (y - 216) / 2;
        ink = glyphs[gx / 8][gy] & (1u << (gx % 8));
      }
      if ((pixels[y * width + x] & 0xffffff) != (ink ? 0xffffffu : 0u))
        return false;
    }
  return true;
}
} // namespace
TEST_CASE("SDL native GS scanout") {
  const char *path = std::getenv("REEMOTION_TEST_SDL_HOST_ELF");
  REQUIRE(path);
  if (!path)
    return;
  auto package = support::file_io::read(path);
  REQUIRE(package);
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
  gs::Core core(**renderer);
  gs::Transport transport;
  runtime::SerialOptions options;
  options.engine = runtime::SerialEngine::automatic;
  options.cop1 = interpreter::Cop1Access::enabled;
  options.cop2 = interpreter::Cop2Access::enabled;
  options.iop_services = true;
  options.arguments = {"host:hello-reemotion.elf"};
  const char *root = std::getenv("REEMOTION_TEST_IOP_DATA");
  REQUIRE(root);
  options.data_directory = root;
  options.graphics = transport.port();
  std::stop_source stop;
  options.stop = stop.get_token();
  support::coroutine::Scheduler scheduler;
  std::optional<Error> graphics_error;
  REQUIRE(scheduler.post(host::detail::graphics_task(scheduler, transport, core,
                                                     stop, graphics_error)));
  std::optional<Result<runtime::SerialResult, runtime::SerialError>> result;
  std::atomic<bool> done{};
  std::thread ee([&] {
    result.emplace(runtime::execute_serial_package(*package, options));
    done.store(true);
  });
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
  unsigned correct = 0;
  unsigned last_white = 0, last_black = 0;
  std::uint64_t observed = 0;
  std::string error;
  while (!done.load() && std::chrono::steady_clock::now() < deadline) {
    auto round = scheduler.poll();
    if (!round || graphics_error) {
      error = !round ? round.error().message : graphics_error->message;
      break;
    }
    if (transport.presented() != observed) {
      observed = transport.presented();
      if ((*renderer)->width()) {
        auto pixels = (*renderer)->readback();
        if (pixels) {
          unsigned white = 0, black = 0;
          for (auto v : *pixels) {
            white += (v & 0xffffff) == 0xffffff;
            black += (v & 0xffffff) == 0;
          }
          last_white = white;
          last_black = black;
          correct = expected_hello(*pixels, (*renderer)->width(),
                                   (*renderer)->height())
                        ? correct + 1
                        : 0;
          {
            std::ofstream ppm(std::filesystem::path(path).parent_path() /
                                  "hello.actual.ppm",
                              std::ios::binary);
            ppm << "P6\n"
                << (*renderer)->width() << ' ' << (*renderer)->height()
                << "\n255\n";
            for (auto v : *pixels) {
              const char rgb[]{char(v), char(v >> 8), char(v >> 16)};
              ppm.write(rgb, 3);
            }
          }
        }
      }
      if (correct >= 3)
        break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  stop.request_stop();
  transport.cancel();
  scheduler.stop();
  const auto drained = scheduler.poll();
  ee.join();
  REQUIRE(drained);
  CHECK(*drained == support::coroutine::PollState::stopped);
  INFO(error);
  const std::string execution_error =
      result && !*result ? result->error().message : "";
  INFO(execution_error);
  CHECK(error.empty());
  CAPTURE(last_white);
  CAPTURE(last_black);
  CAPTURE(observed);
  CHECK(correct >= 3);
  REQUIRE(result);
  REQUIRE_FALSE(*result);
  if (!*result) {
    CHECK(result->error().kind == runtime::SerialErrorKind::stopped);
    CHECK(result->error().output.find("Hello ReEmotion!") != std::string::npos);
    std::ofstream serial(std::filesystem::path(path).parent_path() /
                         "hello.gs.serial.txt");
    serial << result->error().output;
  }
}

// Manual commercial-input check through the existing executable. Inputs and
// captured evidence stay outside tracked fixtures; a clean stop is not boot.
TEST_CASE("GS bounded game startup" *
          doctest::skip(std::getenv("REEMOTION_TEST_GAME_PACKAGE") ==
                        nullptr)) {
  const auto package_path =
      std::filesystem::path(std::getenv("REEMOTION_TEST_GAME_PACKAGE"));
  const char *iso = std::getenv("REEMOTION_TEST_GAME_ISO");
  std::uint32_t seconds = 20;
  if (const char *duration = std::getenv("REEMOTION_TEST_GAME_SECONDS")) {
    const auto end = duration + std::char_traits<char>::length(duration);
    const auto parsed = std::from_chars(duration, end, seconds);
    REQUIRE(parsed.ec == std::errc{});
    REQUIRE(parsed.ptr == end);
    REQUIRE(seconds > 0);
    REQUIRE(seconds <= 3600);
  }
  std::uint64_t frame_limit{};
  if (const char *limit = std::getenv("REEMOTION_TEST_GAME_FRAMES")) {
    const auto end = limit + std::char_traits<char>::length(limit);
    const auto parsed = std::from_chars(limit, end, frame_limit);
    REQUIRE(parsed.ec == std::errc{});
    REQUIRE(parsed.ptr == end);
    REQUIRE(frame_limit > 0);
  }
  const std::string_view selected_engine =
      std::getenv("REEMOTION_TEST_GAME_ENGINE")
          ? std::getenv("REEMOTION_TEST_GAME_ENGINE")
          : "both";
  REQUIRE((selected_engine == "both" || selected_engine == "auto" ||
           selected_engine == "interpreter"));
  struct KeyStep {
    std::uint64_t frame;
    SDL_Scancode key;
    bool down;
  };
  std::vector<KeyStep> keys;
  if (const char *script = std::getenv("REEMOTION_TEST_GAME_KEYS")) {
    std::string_view remaining(script);
    while (!remaining.empty()) {
      REQUIRE(keys.size() < 64);
      const auto comma = remaining.find(',');
      const auto item = remaining.substr(0, comma);
      const auto colon = item.find(':');
      REQUIRE(colon != item.npos);
      std::uint64_t frame{};
      const auto parsed =
          std::from_chars(item.data(), item.data() + colon, frame);
      REQUIRE(parsed.ec == std::errc{});
      REQUIRE(parsed.ptr == item.data() + colon);
      REQUIRE((keys.empty() || frame >= keys.back().frame));
      const auto action = item.substr(colon + 1);
      const bool down = action.ends_with("+");
      REQUIRE((down || action.ends_with("-")));
      const auto name = action.substr(0, action.size() - 1);
      REQUIRE((name == "Z" || name == "X" || name == "Return"));
      keys.push_back({frame,
                      name == "Z"   ? SDL_SCANCODE_Z
                      : name == "X" ? SDL_SCANCODE_X
                                    : SDL_SCANCODE_RETURN,
                      down});
      if (comma == remaining.npos)
        break;
      remaining.remove_prefix(comma + 1);
    }
  }
  const bool use_input = !keys.empty();
  REQUIRE(SDL_InitSubSystem(SDL_INIT_EVENTS) == 0);
  struct Events {
    bool active;
    ~Events() {
      if (active)
        SDL_QuitSubSystem(SDL_INIT_EVENTS);
    }
  } events{true};
  auto package = support::file_io::read(package_path);
  REQUIRE(package);
  support::LoggerOptions logging;
  logging.directory = package_path.parent_path() / "vif1-worker-logs";
  logging.tool_name = "gs-game-startup";
  if (std::getenv("REEMOTION_TEST_GAME_TRACE"))
    logging.level = support::LogLevel::debug;
  auto logger = support::LoggerManager::create(logging);
  REQUIRE(logger);
  std::cout << "GAME log=" << (*logger)->file_path() << '\n';
  if (const auto *enabled = std::getenv("REEMOTION_TEST_GAME_PROFILE_ENABLED"))
    profiling::set_capture_enabled(std::string_view(enabled) != "0");
  for (auto engine :
       {runtime::SerialEngine::automatic, runtime::SerialEngine::interpreter}) {
    if ((selected_engine == "auto" &&
         engine != runtime::SerialEngine::automatic) ||
        (selected_engine == "interpreter" &&
         engine != runtime::SerialEngine::interpreter))
      continue;
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
    gs::Core core(**renderer);
    host::detail::EventWake wake;
    REQUIRE(wake.initialize());
    gs::Transport transport;
    transport.bind_wakeup(&wake, [](void *owner) {
      static_cast<host::detail::EventWake *>(owner)->notify();
    });
    std::stop_source stop;
    support::coroutine::Scheduler scheduler;
    std::optional<Error> graphics_error;
    REQUIRE(scheduler.post(host::detail::graphics_task(
        scheduler, transport, core, stop, graphics_error)));
    runtime::SerialOptions options;
    options.engine = engine;
    if (const char *trace = std::getenv("REEMOTION_TEST_GAME_PROFILE_TRACE"))
      options.profiling_output.path = trace;
    if (const char *kinds =
            std::getenv("REEMOTION_TEST_GAME_PROFILE_POINT_KINDS"))
      options.profiling_output.point_kinds = std::strtoull(kinds, nullptr, 0);
    if (const char *limit =
            std::getenv("REEMOTION_TEST_GAME_PROFILE_MAX_BYTES"))
      options.profiling_output.max_bytes = std::strtoull(limit, nullptr, 10);
    if (const char *start = std::getenv("REEMOTION_TEST_GAME_PROFILE_START_NS"))
      options.profiling_output.start_virtual_ns =
          std::strtoull(start, nullptr, 10);
    if (const char *end = std::getenv("REEMOTION_TEST_GAME_PROFILE_END_NS"))
      options.profiling_output.end_virtual_ns = std::strtoull(end, nullptr, 10);
    options.cop1 = interpreter::Cop1Access::enabled;
    options.cop2 = interpreter::Cop2Access::enabled;
    options.iop_services = true;
    if (iso)
      options.iso_path = iso;
    options.data_directory = package_path.parent_path() / "data";
    options.code_capture.directory = package_path.parent_path() / "ee";
    options.graphics = transport.port();
    options.stop = stop.get_token();
    std::shared_ptr<runtime::AudioBuffer> audio;
    std::optional<test::AudioWave> audio_recording;
    if (const char *capture = std::getenv("REEMOTION_TEST_GAME_AUDIO")) {
      REQUIRE(selected_engine != "both"); // Each file belongs to one execution.
      audio = std::make_shared<runtime::AudioBuffer>();
      options.audio = audio;
      audio_recording.emplace(capture);
    }
    bool audio_good = true;
    auto drain_audio = [&] {
      if (!audio)
        return;
      std::array<std::int16_t, 512> pcm{};
      // Only this main-thread diagnostic consumes PCM; no SDL sink is bound.
      while (const auto count = audio->read_available(pcm))
        audio_good &= audio_recording->append(std::span(pcm).first(count));
    };
    support::LatestSnapshot<host::InputSnapshot> inputs;
    host::InputSnapshot input;
    input.focused = true;
    inputs.publish(input);
    if (use_input)
      options.pad_input = {
          &inputs, [](const void *owner) noexcept {
            return host::keyboard_pad(
                static_cast<support::LatestSnapshot<host::InputSnapshot> *>(
                    const_cast<void *>(owner))
                    ->read_latest());
          }};
    std::optional<Result<runtime::SerialResult, runtime::SerialError>> result;
    std::atomic<bool> done{};
    std::thread ee([&] {
      result.emplace(runtime::execute_serial_package(*package, options));
      done.store(true, std::memory_order_release);
      wake.notify();
    });
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    bool expired{}, candidate{};
    std::uint64_t inspected_presentation{}, first_candidate{};
    const bool first_image = std::getenv("REEMOTION_TEST_GAME_FIRST_IMAGE");
    std::size_t key_step{};
    std::uint64_t captured{};
    bool input_failed{};
    while (!done.load(std::memory_order_acquire)) {
      wake.begin_round();
      drain_audio();
      auto round = scheduler.poll();
      if (!round || graphics_error)
        break;
      while (key_step < keys.size() &&
             keys[key_step].frame <= transport.presented()) {
        const auto step = keys[key_step++];
        SDL_Event event{};
        event.type = step.down ? SDL_KEYDOWN : SDL_KEYUP;
        event.key.keysym.scancode = step.key;
        if (SDL_PushEvent(&event) != 1) {
          input_failed = true;
          break;
        }
        std::cout << "GAME SDL key frame=" << transport.presented()
                  << " scancode=" << unsigned(step.key) << " down=" << step.down
                  << std::endl;
      }
      if (input_failed)
        break;
      bool received_event = false;
      {
        SDL_Event event{};
        bool changed{};
        while (SDL_PollEvent(&event)) {
          received_event = true;
          if (use_input &&
              (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP)) {
            input.keys[event.key.keysym.scancode] = event.type == SDL_KEYDOWN;
            changed = true;
          }
        }
        if (changed)
          inputs.publish(input);
        if (use_input && transport.presented() / 30 > captured / 30) {
          captured = transport.presented();
          const auto path =
              package_path.parent_path() /
              (std::string("game-input-") +
               (engine == runtime::SerialEngine::automatic ? "auto-"
                                                           : "interpreter-") +
               std::to_string(captured) + ".rgba");
          auto pixels = (*renderer)->readback();
          if (pixels) {
            std::ofstream output(path, std::ios::binary);
            output.write(reinterpret_cast<const char *>(pixels->data()),
                         pixels->size() * 4);
            std::cout << "GAME capture frame=" << captured
                      << " scanout=" << (*renderer)->width() << 'x'
                      << (*renderer)->height() << " file=" << path << std::endl;
          }
        }
      }
      if (first_image && transport.presented() != inspected_presentation) {
        inspected_presentation = transport.presented();
        if (!first_candidate) {
          auto image = (*renderer)->readback();
          if (image && !image->empty() &&
              !std::all_of(image->begin(), image->end(),
                           [&](auto p) { return p == image->front(); }))
            first_candidate = inspected_presentation;
        }
        if (first_candidate && inspected_presentation - first_candidate >= 2) {
          // Allow a complete pair of display fields after the first change.
          // Inspect the artifact; variation alone is not a boot assertion.
          candidate = true;
          break;
        }
      }
      if (frame_limit && transport.presented() >= frame_limit)
        break;
      if (std::chrono::steady_clock::now() >= deadline) {
        expired = true;
        break;
      }
      // Like the product SDL loop, wake for work instead of imposing a
      // 1ms pause after every bounded GS batch. NULL leaves input queued for
      // the ordinary event drain in the next round.
      // A drained hint can cover commands published after this round's pump.
      // Recheck work before waiting, just as Application does after draining.
      if (!received_event)
        SDL_WaitEventTimeout(nullptr, 16);
    }
    stop.request_stop();
    transport.cancel();
    scheduler.stop();
    const auto drained = scheduler.poll();
    ee.join();
    // Owner counters have published before join; profiling records are binary.
    drain_audio();
    if (audio_recording) {
      CHECK(audio_good);
      CHECK(audio_recording->finish());
      std::cout << "GAME audio frames=" << audio_recording->frames()
                << " rate=48000 channels=2 S16LE file="
                << std::getenv("REEMOTION_TEST_GAME_AUDIO") << '\n';
    }
    CHECK_FALSE(input_failed);
    REQUIRE(drained);
    CHECK(*drained == support::coroutine::PollState::stopped);
    REQUIRE(result);
    std::cout << "GAME engine="
              << (engine == runtime::SerialEngine::automatic ? "auto"
                                                             : "interpreter")
              << " deadline=" << expired << " image_candidate=" << candidate
              << " first_candidate=" << first_candidate
              << " presentations=" << transport.presented()
              << " success=" << bool(*result) << '\n';
    if (*result) {
      std::cout << "GAME exit=" << (*result)->exit_code
                << " vu1_starts=" << (*result)->vu1_starts
                << " vu1_pairs=" << (*result)->vu1_retired
                << " ee_native_entries=" << (*result)->ee_native_entries
                << " ee_interpreted=" << (*result)->interpreted_retired
                << " iop_native=" << (*result)->iop.native_retired
                << " iop_interpreted=" << (*result)->iop.interpreted_retired
                << '\n';
      std::cout << (*result)->output;
    } else {
      std::cout << "GAME error_kind=" << unsigned(result->error().kind)
                << " message=" << result->error().message << '\n';
      std::cout << result->error().output;
    }
    if (graphics_error)
      std::cout << "GAME GS error=" << graphics_error->message << '\n';
    auto pixels = (*renderer)->readback();
    if (pixels) {
      const auto suffix =
          engine == runtime::SerialEngine::automatic ? "auto" : "interpreter";
      const auto path = package_path.parent_path() /
                        (std::string("gif-paths-game-") + suffix + ".rgba");
      std::ofstream output(path, std::ios::binary);
      output.write(reinterpret_cast<const char *>(pixels->data()),
                   pixels->size() * 4);
      const bool uniform =
          pixels->empty() ||
          std::all_of(pixels->begin(), pixels->end(),
                      [&](auto p) { return p == pixels->front(); });
      std::cout << "GAME scanout=" << (*renderer)->width() << 'x'
                << (*renderer)->height() << " uniform=" << uniform
                << " first_pixel=" << (pixels->empty() ? 0 : pixels->front())
                << " file=" << path << '\n';
      CHECK(output.good());
    }
    std::cout
        << "GAME observation only; no game-boot or first-frame assertion\n";
  }
}

TEST_CASE("GS native FIFO and finish homebrew") {
  const char *path = std::getenv("REEMOTION_TEST_GS_HOST_ELF");
  REQUIRE(path);
  if (!path)
    return;
  auto bytes = support::file_io::read(path);
  REQUIRE(bytes);
  const char *expected_path = std::getenv("REEMOTION_TEST_GS_OUTPUT");
  REQUIRE(expected_path);
  auto expected = support::file_io::read(expected_path);
  REQUIRE(expected);
  int group = -1;
  if (const char *selected = std::getenv("REEMOTION_TEST_GS_GROUP")) {
    const auto end = selected + std::char_traits<char>::length(selected);
    const auto parsed = std::from_chars(selected, end, group);
    REQUIRE(parsed.ec == std::errc{});
    REQUIRE(parsed.ptr == end);
    REQUIRE(group >= 0);
    REQUIRE(unsigned(group) < gs_cases::group_count);
  }
  for (auto engine :
       {runtime::SerialEngine::automatic, runtime::SerialEngine::interpreter}) {
    // The runner gives each engine an independent process and output directory.
    // Manual invocation without a selector still checks both complete runs.
    const char *selected_engine = std::getenv("REEMOTION_TEST_GS_ENGINE");
    if (selected_engine) {
      REQUIRE((std::string_view(selected_engine) == "auto" ||
               std::string_view(selected_engine) == "interpreter"));
      if ((std::string_view(selected_engine) == "auto") !=
          (engine == runtime::SerialEngine::automatic))
        continue;
    }
    auto renderer = gs::VulkanRenderer::create();
    REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
    const bool automatic = engine == runtime::SerialEngine::automatic;
    const char *artifact_root = std::getenv("REEMOTION_TEST_GS_ARTIFACT_DIR");
    const auto directory =
        (artifact_root ? std::filesystem::path(artifact_root)
                       : std::filesystem::path(path).parent_path()) /
        (automatic ? "gs-auto" : "gs-interpreter");
    std::filesystem::create_directories(directory);
    CaseBackend backend(**renderer, directory, group);
    gs::Core core(backend);
    gs::Transport transport;
    runtime::SerialOptions options;
    options.engine = engine;
    if (const char *trace = std::getenv("REEMOTION_TEST_GAME_PROFILE_TRACE"))
      options.profiling_output.path = trace;
    if (const char *kinds =
            std::getenv("REEMOTION_TEST_GAME_PROFILE_POINT_KINDS"))
      options.profiling_output.point_kinds = std::strtoull(kinds, nullptr, 0);
    if (const char *limit =
            std::getenv("REEMOTION_TEST_GAME_PROFILE_MAX_BYTES"))
      options.profiling_output.max_bytes = std::strtoull(limit, nullptr, 10);
    if (const char *start = std::getenv("REEMOTION_TEST_GAME_PROFILE_START_NS"))
      options.profiling_output.start_virtual_ns =
          std::strtoull(start, nullptr, 10);
    if (const char *end = std::getenv("REEMOTION_TEST_GAME_PROFILE_END_NS"))
      options.profiling_output.end_virtual_ns = std::strtoull(end, nullptr, 10);
    options.graphics = transport.port();
    if (group >= 0)
      options.arguments = {"homebrew-gs", std::to_string(group)};
    std::stop_source stop;
    options.stop = stop.get_token();
    std::atomic<bool> done{};
    std::optional<Result<runtime::SerialResult, runtime::SerialError>> result;
    std::thread ee([&] {
      result.emplace(runtime::execute_serial_package(*bytes, options));
      done.store(true, std::memory_order_release);
    });
    bool pumped = true;
    // The display suite advances real virtual fields by executing the same
    // guest polling instructions in both engines. Raw interpretation retires
    // hundreds of millions of these instructions; retain the full input and
    // nominal clock rather than shortening fields to fit the native deadline.
    const auto end = std::chrono::steady_clock::now() +
                     std::chrono::seconds(automatic ? 240 : 1800);
    while (!done.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < end) {
      auto p = transport.pump(core);
      if (!p) {
        pumped = false;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!done.load()) {
      stop.request_stop();
      transport.cancel();
    }
    ee.join();
    REQUIRE(pumped);
    REQUIRE(result);
    if (!*result) {
      std::ofstream serial(directory / "incomplete.serial.txt");
      serial << result->error().output;
      FAIL_CHECK(result->error().message);
      return;
    }
    REQUIRE_MESSAGE(*result, (*result ? "" : result->error().message));
    REQUIRE(transport.pump(core));
    CHECK(result->value().exit_code == 0);
    CHECK(result->value().used_interpreter == !automatic);
    CHECK((result->value().ee_native_entries > 0) == automatic);
    std::string expected_serial(
        reinterpret_cast<const char *>(expected->data()), expected->size());
    if (group >= 0) {
      std::istringstream lines(expected_serial);
      expected_serial.clear();
      for (std::string line; std::getline(lines, line);) {
        bool include =
            line.starts_with("GS FINISH ") || line.starts_with("GS suite ");
        for (auto index : backend.indices)
          include |= line.starts_with(std::string("GS ") +
                                      gs_cases::cases[index].name + " ");
        if (include)
          expected_serial += line + '\n';
      }
    }
    std::string normalized = result->value().output;
    normalized.erase(std::remove(normalized.begin(), normalized.end(), '\r'),
                     normalized.end());
    CHECK(normalized == expected_serial);
    CHECK(backend.checked == backend.indices.size());
    CHECK(backend.correct);
    std::ofstream execution(directory / "execution.json");
    execution << "{\n  \"engine\": \"" << (automatic ? "auto" : "interpreter")
              << "\",\n  \"profiling_enabled\": "
              << (profiling::enabled() ? "true" : "false")
              << ",\n  \"ee_native_entries\": "
              << result->value().ee_native_entries
              << ",\n  \"used_interpreter\": "
              << (result->value().used_interpreter ? "true" : "false")
              << ",\n  \"checked_cases\": " << backend.checked
              << ",\n  \"exit_code\": " << result->value().exit_code
              << ",\n  \"group\": " << group << ",\n  \"primary_cases\": [";
    bool separator = false;
    for (auto index : backend.indices) {
      if (group >= 0 && gs_cases::group_for(index) != unsigned(group))
        continue;
      execution << (separator ? "," : "") << index;
      separator = true;
    }
    execution << "],\n  \"primary_names\": [";
    separator = false;
    for (auto index : backend.indices) {
      if (group >= 0 && gs_cases::group_for(index) != unsigned(group))
        continue;
      execution << (separator ? "," : "") << '"' << gs_cases::cases[index].name
                << '"';
      separator = true;
    }
    execution << "],\n  \"control_cases\": [";
    if (group > 0)
      execution << gs_cases::red_case;
    execution << "],\n  \"total_cases\": " << gs_cases::count << "\n}\n";
    CHECK(execution.good());
    CHECK(transport.presented() >= 3);
    REQUIRE(core.present()); // Observe the completed final frame, after KExit.
    auto pixels = (*renderer)->readback();
    REQUIRE(pixels);
    REQUIRE(pixels->size() == 64 * 64);
    CHECK(std::all_of(pixels->begin(), pixels->end(),
                      [](auto p) { return p == 0xff0000ff; }));
    std::ofstream serial(directory / "serial.txt");
    serial << result->value().output;
  }
}

static std::uint64_t gs_cpu_time() {
  timespec t{};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t))
    return 0;
  return std::uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
}

TEST_CASE("GS manual throughput" *
          doctest::skip(std::getenv("REEMOTION_TEST_GS_BENCHMARK") ==
                        nullptr)) {
  std::unique_ptr<profiling::BinarySession> binary_capture;
  if (const char *path = std::getenv("REEMOTION_TEST_GAME_PROFILE_TRACE")) {
    auto session = profiling::BinarySession::create({.path = path});
    REQUIRE(session);
    binary_capture = std::move(*session);
  }
  const std::string_view workload = std::getenv("REEMOTION_TEST_GS_BENCHMARK");
  const bool direct = workload == "warm_direct";
  const bool controls = workload == "pixel_controls";
  const bool pipeline_controls = workload == "pipeline_controls";
  const bool cold = workload == "cold_indexed";
  const bool aliases = workload == "gpu_aliases";
  const bool palettes = workload == "palette_changes";
  const bool copies = workload == "local_copies";
  const bool fifo = workload == "guest_fifo";
  const bool points = workload == "point_primitives";
  const bool lines = workload == "line_primitives";
  const bool aa_triangles = workload == "aa_triangles";
  const bool cold_mips = workload == "cold_mips";
  const bool warm_mips = workload == "warm_mips";
  const bool mip_aliases = workload == "mip_aliases";
  const bool display_merge = workload == "display_merge";
  const bool display_feedback = workload == "display_feedback";
  REQUIRE((copies || fifo || direct || controls || pipeline_controls || cold ||
           aliases || palettes || points || lines || aa_triangles ||
           cold_mips || warm_mips || mip_aliases || display_merge ||
           display_feedback || workload == "warm_indexed"));
  auto renderer = gs::VulkanRenderer::create();
  REQUIRE_MESSAGE(renderer, (renderer ? "" : renderer.error().message));
  gs::Core core(**renderer);
  std::array<gs_cases::Qword, gs_cases::capacity> storage;
  const std::string_view name = display_merge      ? "scan_controls_0"
                                : display_feedback ? "scan_feedback_sampling"
                                : copies           ? "move_ct32_z32"
                                : fifo             ? "read_ct32_dma"
                                : points           ? "point_round"
                                : lines            ? "line_octant_0"
                                : aa_triangles     ? "aa_triangle"
                                : cold_mips || warm_mips ? "mip_fixed_3"
                                : mip_aliases            ? "mip_color_alias"
                                : pipeline_controls      ? "fog_half"
                                : controls ? "pabe_fba_after_blend"
                                : direct   ? "stq_ad"
                                : aliases  ? "clut_draw_reload"
                                           : "clut_shared_contexts";
  unsigned index = 0;
  while (index < gs_cases::count &&
         std::string_view(gs_cases::cases[index].name) != name)
    ++index;
  REQUIRE(index < gs_cases::count);
  gs_cases::Packet packet{storage.data()};
  gs_cases::build(packet, index);
  REQUIRE(packet.valid);
  const auto bytes = std::as_bytes(std::span(storage).first(packet.size));
  RecordingGs recording;
  gs::Core capture(recording);
  REQUIRE(capture.gif(bytes));
  REQUIRE_FALSE(recording.draws.empty());
  REQUIRE(core.gif(bytes));
  if (display_merge || display_feedback) {
    const auto step = gs_cases::scan_registers(
        gs_cases::scan_specs[index -
                             gs_cases::first_kind(gs_cases::Kind::Scan)]);
    gs::Scanout scan{};
    scan.pmode = step.priv[0];
    scan.smode1 = step.priv[1];
    scan.smode2 = step.priv[2];
    scan.dispfb[0] = step.priv[7];
    scan.dispfb[1] = step.priv[9];
    scan.display[0] = step.priv[8];
    scan.display[1] = step.priv[10];
    scan.extbuf = step.priv[11];
    scan.extdata = step.priv[12];
    scan.extwrite = display_feedback ? step.priv[13] : 0;
    scan.bgcolor = step.priv[14];
    REQUIRE((*renderer)->present(
        scan)); // Exclude allocation and initial alias materialization.
    const unsigned iterations = 32;
    const auto before = (*renderer)->statistics();
    const auto begin = std::chrono::steady_clock::now();
    for (unsigned n = 0; n < iterations; ++n)
      REQUIRE((*renderer)->present(scan));
    REQUIRE((*renderer)->finish());
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now() - begin)
                             .count();
    const auto after = (*renderer)->statistics();
    std::cout << "GS_BENCHMARK {\"workload\":\"" << workload
              << "\",\"iterations\":" << iterations
              << ",\"elapsed_ns\":" << elapsed << ",\"uploaded_bytes\":"
              << after.uploaded_bytes - before.uploaded_bytes
              << ",\"texture_decodes\":"
              << after.texture_decodes - before.texture_decodes
              << ",\"clut_loads\":" << after.clut_loads - before.clut_loads
              << ",\"descriptor_updates\":"
              << after.descriptor_updates - before.descriptor_updates
              << ",\"submissions\":" << after.submissions - before.submissions
              << ",\"fence_waits\":" << after.fence_waits - before.fence_waits
              << ",\"readback_bytes\":"
              << after.readback_bytes - before.readback_bytes << "}\n";
    CHECK_GS_STATISTICS(after.texture_decodes == before.texture_decodes);
    CHECK_GS_STATISTICS(after.clut_loads == before.clut_loads);
    CHECK_GS_STATISTICS(after.submissions - before.submissions == iterations);
    CHECK_GS_STATISTICS(after.fence_waits - before.fence_waits == iterations);
    CHECK_GS_STATISTICS(after.readback_bytes == before.readback_bytes);
    // Both fixed-buffer compute sets survive the completed warmup field.
    CHECK_GS_STATISTICS(after.descriptor_updates == before.descriptor_updates);
    REQUIRE(check_scan_image(
        **renderer, index - gs_cases::first_kind(gs_cases::Kind::Scan), {}));
    if (display_feedback)
      REQUIRE(check_case(**renderer, index));
    else {
      auto ram = (*renderer)->read_local_memory(0, 16384);
      REQUIRE(ram);
      for (unsigned at = 0; at < ram->size(); at += 4)
        CHECK(word(*ram, at) == 0x80112233);
    }
    return;
  }
  const auto draw = recording.draws.front();
  auto load = recording.cluts.empty() ? gs::ClutLoad{} : recording.cluts.back();
  if (cold || cold_mips) {
    REQUIRE((*renderer)->reset());
    if (cold)
      REQUIRE((*renderer)->load_clut(load));
    REQUIRE((*renderer)->finish());
  }
  std::array<gs_cases::Qword, 8> read_setup;
  gs_cases::Packet read_packet{read_setup.data()};
  read_packet.ad(0x50, gs_cases::texture_base / 256 | (2ULL << 16));
  read_packet.ad(0x51, 0);
  read_packet.ad(0x52, 96 | (1ULL << 32));
  read_packet.ad(0x53, 1);
  const auto read_bytes = std::as_bytes(std::span(read_setup));
  std::array<std::byte, 384> fifo_data{};
  if (copies) {
    REQUIRE(recording.moves.size() == 1);
    REQUIRE((*renderer)->move(recording.moves[0][0], 0, 64 | (64ULL << 32)));
    REQUIRE((*renderer)->finish());
  }
  if (fifo) {
    REQUIRE(core.write(0x12001040, 1));
    REQUIRE(core.read_fifo(fifo_data));
    REQUIRE(core.write(0x12001040, 0));
  }
  const unsigned iterations = cold || cold_mips ? 1 : fifo ? 32 : 1024;
  const auto before = (*renderer)->statistics();
  const auto begin = std::chrono::steady_clock::now();
  const auto cpu_begin = gs_cpu_time();
  for (unsigned n = 0; n < iterations; ++n) {
    if (copies) {
      REQUIRE((*renderer)->move(recording.moves[0][0], 0, 64 | (64ULL << 32)));
      continue;
    }
    if (fifo) {
      REQUIRE(core.gif(read_bytes));
      REQUIRE(core.write(0x12001040, 1));
      for (unsigned i = 0; i < 24; ++i)
        REQUIRE(core.read_fifo(std::span(fifo_data).subspan(i * 16, 16)));
      REQUIRE(core.write(0x12001040, 0));
      continue;
    }
    if (aliases || mip_aliases)
      REQUIRE((*renderer)->draw(recording.draws[1]));
    if (palettes) {
      load.tex0 =
          (load.tex0 & ~(0x3fffULL << 37)) |
          (std::uint64_t((n & 1) ? gs_cases::palette_b : gs_cases::palette_a) /
               256
           << 37);
    }
    if (aliases || palettes)
      REQUIRE((*renderer)->load_clut(load));
    REQUIRE((*renderer)->draw(draw));
  }
  const auto record_cpu = gs_cpu_time() - cpu_begin;
  REQUIRE((*renderer)->finish());
  const auto cpu_elapsed = gs_cpu_time() - cpu_begin;
  const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now() - begin)
                           .count();
  const auto after = (*renderer)->statistics();
  std::cout << "GS_BENCHMARK {\"workload\":\"" << workload
            << "\",\"iterations\":" << iterations
            << ",\"elapsed_ns\":" << elapsed
            << ",\"record_cpu_ns\":" << record_cpu
            << ",\"cpu_ns\":" << cpu_elapsed << ",\"uploaded_bytes\":"
            << after.uploaded_bytes - before.uploaded_bytes
            << ",\"texture_decodes\":"
            << after.texture_decodes - before.texture_decodes
            << ",\"clut_loads\":" << after.clut_loads - before.clut_loads
            << ",\"descriptor_updates\":"
            << after.descriptor_updates - before.descriptor_updates
            << ",\"submissions\":" << after.submissions - before.submissions
            << ",\"fence_waits\":" << after.fence_waits - before.fence_waits
            << ",\"readback_bytes\":"
            << after.readback_bytes - before.readback_bytes << "}\n";
  CHECK_GS_STATISTICS(after.texture_decodes - before.texture_decodes ==
                      (cold_mips     ? 1u
                       : mip_aliases ? iterations
                                     : unsigned(cold)));
  CHECK_GS_STATISTICS(after.clut_loads - before.clut_loads ==
                      (aliases || palettes ? iterations : 0));
  CHECK_GS_STATISTICS(after.submissions - before.submissions ==
                      (fifo ? iterations : 1));
  CHECK_GS_STATISTICS(after.fence_waits - before.fence_waits ==
                      (fifo ? iterations : 1));
  CHECK_GS_STATISTICS(after.readback_bytes - before.readback_bytes ==
                      (fifo ? iterations * 384 : 0));
  CHECK_GS_STATISTICS(after.descriptor_updates - before.descriptor_updates <=
                      (fifo ? iterations : 4));
  if (fifo)
    for (unsigned i = 0; i < 96; ++i)
      CHECK(word(fifo_data, i * 4) == 0xc0804020);
  if (copies) {
    auto raw = (*renderer)->read_local_memory(0, 4U << 20);
    REQUIRE(raw);
    for (unsigned y = 0; y < 64; ++y)
      for (unsigned x = 0; x < 64; ++x)
        CHECK(word(*raw, *gs::pixel_address(0x30, 0x280000, 64, x, y)) ==
              (y == 0 && x < 8 ? 0xc0804020 : 0));
  }
  if (aliases) {
    auto ram = (*renderer)->read_local_memory(0, 4U << 20);
    REQUIRE(ram);
    for (unsigned y = 0; y < 64; ++y)
      for (unsigned x = 0; x < 64; ++x)
        CHECK(word(*ram, *gs::pixel_address(0, 0, 64, x, y)) == 0x80ff0000);
  } else
    REQUIRE(check_case(**renderer, index));
}

#undef CHECK_GS_STATISTICS
