#define SDL_MAIN_HANDLED
#include "reemotion/host/application.hpp"
#include "event_wake.hpp"
#include "gs_task.hpp"
#include "reemotion/support/crash.hpp"
#include "reemotion/support/latest_snapshot.hpp"
#include "reemotion/support/logger.hpp"
#include <SDL.h>
#include <SDL_vulkan.h>
#include <atomic>
#include <cstdlib>

namespace reemotion::host {
namespace {
Error sdl_error(const char *operation) {
  return {std::make_error_code(std::errc::io_error),
          std::string(operation) + ": " + SDL_GetError()};
}
Error invalid(const char *message) {
  return {std::make_error_code(std::errc::invalid_argument), message};
}
} // namespace

struct Application::Impl {
  SDL_Window *window{};
  SDL_threadID owner{};
  detail::EventWake wake_event;
  Uint32 window_id{};
  std::stop_source stop;
  runtime::ExecutionControl owned_control;
  runtime::ExecutionControl *control = &owned_control;
  bool shown_paused{};
  std::string base_title;
  bool input_paused{}, audio_paused{};
  InputSnapshot input; // Main-thread owned; never read by the worker.
  support::LatestSnapshot<InputSnapshot> snapshots;
  // Execution-owner cache, initialized like the mailbox. Neither SDL nor any
  // other reader accesses these fields. There is still only one input mailbox.
  InputSnapshot execution_input{};
  runtime::PadInput execution_pad = keyboard_pad(execution_input);
  void refresh_execution_input() noexcept {
    if (snapshots.try_read_latest(execution_input))
      execution_pad = keyboard_pad(execution_input);
  }
  bool input_changed{};
  std::atomic<bool> completed{false};
  bool initialized{}, ran{};
  std::unique_ptr<gs::Transport> graphics;
  std::unique_ptr<gs::VulkanRenderer> renderer;
  std::unique_ptr<gs::Core> gs_core;
  bool vulkan_loaded{};
  SDL_AudioDeviceID audio_device{};
  std::shared_ptr<runtime::AudioBuffer> audio;
  bool audio_initialized{};

  ~Impl() {
    // Destruction is a main-thread ownership contract, not an asynchronous
    // attempt to tear down a window while native/provider frames are active.
    if (initialized && SDL_ThreadID() != owner)
      std::abort();
    if (audio_device)
      SDL_CloseAudioDevice(audio_device);
    if (audio_initialized)
      SDL_QuitSubSystem(SDL_INIT_AUDIO);
    gs_core.reset();
    renderer.reset();
    graphics.reset();
    if (window)
      SDL_DestroyWindow(window);
    if (vulkan_loaded)
      SDL_Vulkan_UnloadLibrary();
    if (initialized)
      SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
  }
  void wake() const noexcept { wake_event.notify(); }
  template <typename T> void update(T &field, T value) noexcept {
    if (field != value) {
      field = value;
      input_changed = true;
    }
  }
  void event(const SDL_Event &event) {
    // SDL transfers ownership of these optional text/drop payloads to the
    // consumer even though this shell does not yet expose a text or file UI.
    if (event.type == SDL_DROPFILE || event.type == SDL_DROPTEXT) {
      SDL_free(event.drop.file);
      return;
    }
    if (event.type == SDL_TEXTEDITING_EXT) {
      SDL_free(event.editExt.text);
      return;
    }
    if (event.type == SDL_QUIT ||
        (event.type == SDL_WINDOWEVENT && event.window.windowID == window_id &&
         event.window.event == SDL_WINDOWEVENT_CLOSE)) {
      stop.request_stop();
      if (graphics)
        graphics->cancel();
      return;
    }
    if (event.type == SDL_WINDOWEVENT && event.window.windowID == window_id) {
      switch (event.window.event) {
      case SDL_WINDOWEVENT_FOCUS_GAINED:
        update(input.focused, true);
        break;
      case SDL_WINDOWEVENT_FOCUS_LOST:
        update(input.focused, false);
        for (auto &key : input.keys)
          update(key, false);
        update(input.mouse_buttons, std::uint32_t{0});
        input.pad_press_counts.fill(0);
        ++input.input_reset_generation;
        input_changed = true;
        break;
      case SDL_WINDOWEVENT_SIZE_CHANGED:
        if (event.window.data1 > 0 && event.window.data2 > 0) {
          update(input.width, std::uint32_t(event.window.data1));
          update(input.height, std::uint32_t(event.window.data2));
        }
        break;
      }
    } else if ((event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) &&
               event.key.windowID == window_id) {
      if (event.key.keysym.scancode == SDL_SCANCODE_PAUSE) {
        if (event.type == SDL_KEYDOWN && !event.key.repeat)
          control->set_paused(!control->pause_requested());
        return;
      }
      const auto previous = keyboard_pad(input).pressed;
      // SDL routes a real key-down to its keyboard-focus window. Reconcile
      // the snapshot even if a replacement window's focus event was missed;
      // otherwise valid XRDP keys remain masked by stale shell focus state.
      // Key-up must not undo focus-loss clearing (SDL synthesizes releases).
      if (event.type == SDL_KEYDOWN)
        update(input.focused, true);
      const auto code = static_cast<unsigned>(event.key.keysym.scancode);
      if (code < input.keys.size())
        update(input.keys[code], event.type == SDL_KEYDOWN);
      const auto presses = (!control->pause_requested() && !control->paused())
                               ? keyboard_pad(input).pressed & ~previous
                               : 0u;
      for (unsigned bit = 0; bit < input.pad_press_counts.size(); ++bit)
        if (presses & (1u << bit))
          ++input.pad_press_counts[bit];
      support::log(support::LogLevel::debug, "input",
                   "SDL key; scancode={} down={} repeat={} focused={}", code,
                   event.type == SDL_KEYDOWN, unsigned(event.key.repeat),
                   input.focused);
    } else if (event.type == SDL_MOUSEMOTION &&
               event.motion.windowID == window_id) {
      update(input.mouse_x, event.motion.x);
      update(input.mouse_y, event.motion.y);
      update(input.mouse_buttons, event.motion.state);
    } else if ((event.type == SDL_MOUSEBUTTONDOWN ||
                event.type == SDL_MOUSEBUTTONUP) &&
               event.button.windowID == window_id && event.button.button > 0 &&
               event.button.button <= 32) {
      const auto mask = std::uint32_t(1) << (event.button.button - 1);
      if (event.type == SDL_MOUSEBUTTONDOWN)
        update(input.mouse_buttons, input.mouse_buttons | mask);
      else
        update(input.mouse_buttons, input.mouse_buttons & ~mask);
      update(input.mouse_x, event.button.x);
      update(input.mouse_y, event.button.y);
    }
  }
  void publish_input() noexcept {
    if (input_changed) {
      snapshots.publish(input);
      input_changed = false;
    }
  }
  void update_pause() {
    const bool paused = control->pause_requested() || control->paused();
    if (paused != input_paused) {
      input.pad_press_counts.fill(0);
      ++input.input_reset_generation;
      input_changed = true;
      input_paused = paused;
      publish_input();
    }
    if (audio_device && paused != audio_paused) {
      SDL_PauseAudioDevice(audio_device, paused);
      audio_paused = paused;
    }
    if (paused != shown_paused) {
      const std::string title = base_title + (paused ? " [Paused]" : "");
      SDL_SetWindowTitle(window, title.c_str());
      shown_paused = paused;
    }
  }
};

Application::Application(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Application::~Application() = default;
Result<std::unique_ptr<Application>>
Application::create(const WindowOptions &options) {
  static_assert(keyboard_scancode_count == SDL_NUM_SCANCODES);
  if (!options.enabled || !options.width || !options.height ||
      options.width > 16384 || options.height > 16384 ||
      options.title.empty() || options.title.find('\0') != std::string::npos)
    return failure(invalid("Invalid SDL window options"));
  if (SDL_WasInit(SDL_INIT_VIDEO))
    return failure(invalid("SDL video already has an owner"));
  auto impl = std::make_unique<Impl>();
  SDL_SetMainReady();
  if (SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0)
    return failure(sdl_error("Cannot initialize SDL video"));
  impl->owner = SDL_ThreadID();
  impl->initialized = true;
  if (!impl->wake_event.initialize())
    return failure(sdl_error("Cannot register SDL wake event"));
  // This shell deliberately has no renderer/surface. The GS Vulkan owner will
  // select its window flags and create the surface when that backend is added.
  impl->window =
      SDL_CreateWindow(options.title.c_str(), SDL_WINDOWPOS_CENTERED,
                       SDL_WINDOWPOS_CENTERED, options.width, options.height,
                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
  if (!impl->window)
    return failure(sdl_error("Cannot create SDL window"));
  impl->window_id = SDL_GetWindowID(impl->window);
  impl->base_title = options.title;
  impl->input.width = options.width;
  impl->input.height = options.height;
  impl->input.focused =
      (SDL_GetWindowFlags(impl->window) & SDL_WINDOW_INPUT_FOCUS) != 0;
  impl->snapshots.publish(impl->input);
  support::log(support::LogLevel::info, "host",
               "SDL window created; driver={} size={}x{}",
               SDL_GetCurrentVideoDriver(), options.width, options.height);
  return std::unique_ptr<Application>(new Application(std::move(impl)));
}

Result<void> Application::run(ExecutionTask task) {
  auto &state = *impl_;
  if (SDL_ThreadID() != state.owner || state.ran)
    return failure(
        invalid("SDL event loop must run once on its owning thread"));
  state.ran = true;
  // SDL retains its event loop and bounded event wait. This scheduler owns GS;
  // sleep(0) returns it to the next explicit host poll, not to this round.
  support::coroutine::Scheduler scheduler;
  std::optional<Error> loop_error;
  const auto fail_loop = [&](Error error) {
    if (!loop_error)
      loop_error = std::move(error);
    state.stop.request_stop();
    if (state.graphics)
      state.graphics->cancel();
  };
  if (state.graphics) {
    auto posted = scheduler.post(detail::graphics_task(
        scheduler, *state.graphics, *state.gs_core, state.stop, loop_error));
    if (!posted)
      fail_loop(posted.error());
  }
  struct Worker {
    Application &application;
    ExecutionTask task;
    Impl &state;
    std::optional<Error> error{}; // Read by the main owner only after join.
    struct CancelScheduler {
      support::coroutine::Scheduler &scheduler;
      void operator()() const noexcept { scheduler.stop(); }
    };
    using Cancellation = std::stop_callback<CancelScheduler>;
    static support::coroutine::Task
    start(Worker &worker, const ExecutionContext &context,
          std::optional<Cancellation> &cancellation) {
      // Start the root even when the window was already closed, so the
      // execution callback can publish its ordinary cancelled result. Keep
      // cancellation bound until all subsequently posted Runtime work drains.
      cancellation.emplace(context.stop, CancelScheduler{context.scheduler});
      worker.task.execute(worker.task.owner, context);
      co_return;
    }
    static int execute(void *opaque) {
      auto &worker = *static_cast<Worker *>(opaque);
      if (auto stack = support::initialize_crash_thread(); !stack) {
        worker.error = std::move(stack).take_error();
      } else {
        support::coroutine::Scheduler scheduler;
        const ExecutionContext context{worker.state.stop.get_token(),
                                       worker.application, scheduler};
        std::optional<Cancellation> cancellation;
        auto posted = scheduler.post(start(worker, context, cancellation));
        if (!posted)
          worker.error = posted.error();
        else if (auto ran = scheduler.run_until_complete(); !ran)
          worker.error = ran.error();
      }
      if (worker.error) {
        worker.state.stop.request_stop();
        if (worker.state.graphics)
          worker.state.graphics->cancel();
      }
      worker.state.completed.store(true, std::memory_order_release);
      worker.state.wake();
      return 0;
    }
  } worker{*this, task, state};
  SDL_Thread *thread = nullptr;
  if (task.execute && !loop_error) {
    thread = SDL_CreateThread(Worker::execute, "reemotion-ee", &worker);
    if (!thread)
      fail_loop(sdl_error("Cannot start EE execution thread"));
  }
  for (;;) {
    state.wake_event.begin_round();
    state.update_pause();
    if (state.stop.stop_requested() ||
        (thread && state.completed.load(std::memory_order_acquire)))
      scheduler.stop();
    // Exactly one round per SDL iteration, including cooperative cleanup.
    const auto round = scheduler.poll();
    if (!round)
      fail_loop(round.error());
    const bool drained =
        !round || *round == support::coroutine::PollState::stopped;
    if (drained && (!thread || state.completed.load(std::memory_order_acquire)))
      break;
    SDL_Event event{};
    SDL_ClearError();
    if (SDL_WaitEventTimeout(&event, 16)) {
      state.event(event);
      // Bound event draining so a continuous producer cannot starve lifecycle
      // checks or the next main-thread GS round.
      for (unsigned i = 0; i < 256 && SDL_PollEvent(&event); ++i)
        state.event(event);
      state.publish_input();
    } else if (*SDL_GetError()) {
      fail_loop(sdl_error("SDL event wait failed"));
      SDL_Delay(1);
    }
  }
  // Never detach or reclaim guest mappings from the UI thread. The callback
  // first unwinds its own providers/native stack; join establishes publication
  // of its owned result before the driver reads it or destroys SDL.
  if (thread)
    SDL_WaitThread(thread, nullptr);
  if (loop_error)
    return failure(std::move(*loop_error));
  if (worker.error)
    return failure(std::move(*worker.error));
  support::log(support::LogLevel::info, "host",
               "SDL loop finished; execution thread joined");
  return {};
}
std::shared_ptr<runtime::AudioBuffer> Application::enable_audio() {
  auto &s = *impl_;
  if (SDL_ThreadID() != s.owner || s.ran)
    return {};
  if (s.audio)
    return s.audio;
  if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    support::log(support::LogLevel::warn, "audio", "SDL audio unavailable: {}",
                 SDL_GetError());
    return {};
  }
  s.audio_initialized = true;
  auto buffer = std::make_shared<runtime::AudioBuffer>();
  SDL_AudioSpec wanted{};
  wanted.freq = 48000;
  wanted.format = AUDIO_S16SYS;
  wanted.channels = 2;
  wanted.samples = 512;
  wanted.userdata = buffer.get();
  wanted.callback = [](void *p, Uint8 *bytes, int length) {
    static_cast<runtime::AudioBuffer *>(p)->read(
        {reinterpret_cast<std::int16_t *>(bytes), std::size_t(length) / 2});
  };
  s.audio_device = SDL_OpenAudioDevice(nullptr, 0, &wanted, nullptr, 0);
  if (!s.audio_device) {
    support::log(support::LogLevel::warn, "audio",
                 "SDL audio device unavailable: {}", SDL_GetError());
    return {};
  }
  s.audio = std::move(buffer);
  SDL_PauseAudioDevice(s.audio_device, 0);
  support::log(support::LogLevel::info, "audio",
               "SDL output enabled; 48000Hz stereo S16");
  return s.audio;
}
InputSnapshot Application::input() const {
  if (SDL_ThreadID() != impl_->owner)
    std::abort();
  return impl_->input;
}
InputSnapshot ExecutionContext::input() const noexcept {
  auto &state = *application.impl_;
  state.refresh_execution_input();
  return state.execution_input;
}
runtime::PadInput ExecutionContext::pad_input() const noexcept {
  auto &state = *application.impl_;
  state.refresh_execution_input();
  return state.execution_pad;
}
void Application::request_stop() const noexcept {
  impl_->stop.request_stop();
  if (impl_->graphics)
    impl_->graphics->cancel();
  impl_->wake();
}
Result<void>
Application::bind_execution_control(runtime::ExecutionControl &control) {
  if (SDL_ThreadID() != impl_->owner || impl_->ran)
    return failure(invalid("Bind execution control before the SDL loop"));
  impl_->control = &control;
  return {};
}
runtime::ExecutionControl &Application::execution_control() const noexcept {
  return *impl_->control;
}
void Application::set_paused(bool paused) const noexcept {
  impl_->control->set_paused(paused);
  impl_->wake();
}
bool Application::pause_requested() const noexcept {
  return impl_->control->pause_requested();
}
bool Application::paused() const noexcept { return impl_->control->paused(); }
} // namespace reemotion::host

namespace reemotion::host {
Result<gs::Port> Application::enable_graphics() {
  auto &s = *impl_;
  if (SDL_ThreadID() != s.owner || s.ran)
    return failure(
        invalid("GS must be bound before execution on the SDL owner"));
  if (s.graphics)
    return s.graphics->port();
  if (SDL_Vulkan_LoadLibrary(nullptr))
    return failure(sdl_error("Cannot load Vulkan"));
  s.vulkan_loaded = true;
  // Recreate only the empty pre-execution shell with Vulkan surface support.
  int w, h;
  SDL_GetWindowSize(s.window, &w, &h);
  const std::string title = SDL_GetWindowTitle(s.window);
  SDL_DestroyWindow(s.window);
  s.window = SDL_CreateWindow(
      title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h,
      SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
  if (!s.window)
    return failure(sdl_error("Cannot create Vulkan window"));
  s.window_id = SDL_GetWindowID(s.window);
  // The input shell has been destroyed; its focus state is no longer evidence
  // about this Vulkan window. Publish the replacement's initial state too.
  s.input.keys.fill(false);
  s.input.mouse_buttons = 0;
  s.input.pad_press_counts.fill(0);
  ++s.input.input_reset_generation;
  s.input.focused = SDL_GetKeyboardFocus() == s.window;
  s.snapshots.publish(s.input);
  auto renderer =
      gs::VulkanRenderer::create(s.window, gs::IndexCacheStorage::automatic,
                                 gs::ScanoutReconstruction::bob);
  if (!renderer)
    return failure(std::move(renderer).take_error());
  s.renderer = std::move(*renderer);
  s.gs_core = std::make_unique<gs::Core>(*s.renderer);
  s.graphics = std::make_unique<gs::Transport>();
  s.graphics->bind_wakeup(&s, [](void *p) { static_cast<Impl *>(p)->wake(); });
  return s.graphics->port();
}
} // namespace reemotion::host
