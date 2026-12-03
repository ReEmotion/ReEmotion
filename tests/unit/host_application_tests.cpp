#define SDL_MAIN_HANDLED
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "event_wake.hpp"
#include "execution_control_internal.hpp"
#include "iop_pad.hpp"
#include "reemotion/driver/run.hpp"
#include "reemotion/host/application.hpp"
#include <SDL.h>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdlib>
#include <doctest/doctest.h>
#include <future>
#include <sstream>
#include <thread>

using namespace reemotion::host;
namespace {
auto create_window() {
  WindowOptions options;
  options.enabled = true;
  return Application::create(options);
}
Uint32 created_window_id() {
  SDL_Event event{};
  Uint32 id = 0;
  while (SDL_PollEvent(&event))
    if (event.type == SDL_WINDOWEVENT)
      id = event.window.windowID;
  return id;
}
void push(SDL_Event event) { REQUIRE(SDL_PushEvent(&event) == 1); }
} // namespace

TEST_CASE("SDL wake coalesces producers until the next owner round") {
  REQUIRE(SDL_InitSubSystem(SDL_INIT_EVENTS) == 0);
  detail::EventWake wake;
  REQUIRE(wake.initialize());
  SDL_Event events[4];
  SDL_FlushEvents(SDL_USEREVENT, SDL_LASTEVENT);
  for (unsigned round = 0; round < 4; ++round) {
    wake.begin_round();
    std::thread first([&] {
      for (unsigned i = 0; i < 1024; ++i)
        wake.notify();
    });
    std::thread second([&] {
      for (unsigned i = 0; i < 1024; ++i)
        wake.notify();
    });
    first.join();
    second.join();
    CHECK(SDL_PeepEvents(events, 4, SDL_GETEVENT, SDL_USEREVENT,
                         SDL_LASTEVENT) == 1);
    // Draining the event does not open another producer notification slot.
    wake.notify();
    CHECK(SDL_PeepEvents(events, 4, SDL_GETEVENT, SDL_USEREVENT,
                         SDL_LASTEVENT) == 0);
  }
  SDL_QuitSubSystem(SDL_INIT_EVENTS);
}

TEST_CASE("SDL wake survives publication around owner event waiting") {
  REQUIRE(SDL_InitSubSystem(SDL_INIT_EVENTS) == 0);
  detail::EventWake wake;
  REQUIRE(wake.initialize());
  SDL_FlushEvents(SDL_USEREVENT, SDL_LASTEVENT);
  std::atomic<unsigned> published{};
  std::barrier phase(2);
  std::thread producer([&] {
    for (unsigned i = 1; i <= 64; ++i) {
      phase.arrive_and_wait();
      published.store(i, std::memory_order_release);
      wake.notify();
      phase.arrive_and_wait();
    }
  });
  for (unsigned i = 1; i <= 64; ++i) {
    wake.begin_round();
    phase.arrive_and_wait();
    SDL_Event event{};
    if (published.load(std::memory_order_acquire) != i)
      CHECK(SDL_WaitEventTimeout(&event, 1000) == 1);
    phase.arrive_and_wait();
    CHECK(published.load(std::memory_order_acquire) == i);
    SDL_FlushEvents(SDL_USEREVENT, SDL_LASTEVENT);
  }
  producer.join();
  SDL_QuitSubSystem(SDL_INIT_EVENTS);
}

TEST_CASE("SDL filtered wake retries without suppressing later work") {
  REQUIRE(SDL_InitSubSystem(SDL_INIT_EVENTS) == 0);
  detail::EventWake wake;
  REQUIRE(wake.initialize());
  SDL_FlushEvents(SDL_USEREVENT, SDL_LASTEVENT);
  SDL_SetEventFilter(
      [](void *, SDL_Event *event) -> int {
        return event->type < SDL_USEREVENT;
      },
      nullptr);
  wake.notify();
  SDL_SetEventFilter(nullptr, nullptr);
  wake.notify(); // No round reset is needed after a rejected SDL hint.
  SDL_Event event{};
  CHECK(SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_USEREVENT, SDL_LASTEVENT) ==
        1);
  SDL_QuitSubSystem(SDL_INIT_EVENTS);
}

TEST_CASE("Keyboard DS2 mapping uses existing input values and releases on "
          "focus loss") {
  InputSnapshot input;
  input.focused = true;
  input.keys[SDL_SCANCODE_Z] = true;
  auto pad = keyboard_pad(input);
  CHECK(pad.connected);
  CHECK(pad.pressed == 0x4000);
  CHECK(pad.sticks == std::array<std::uint8_t, 4>{128, 128, 128, 128});
  input.keys[SDL_SCANCODE_RETURN] = true;
  input.keys[SDL_SCANCODE_RIGHT] = true;
  CHECK(keyboard_pad(input).pressed == 0x4028);
  input.keys[SDL_SCANCODE_Z] = false;
  CHECK(keyboard_pad(input).pressed == 0x28);
  input.keys.fill(true);
  CHECK(keyboard_pad(input).pressed == 0xffff);
  input.focused = false;
  CHECK(keyboard_pad(input).connected);
  CHECK(keyboard_pad(input).pressed == 0);
}

TEST_CASE("SDL shell owns video and can be recreated after a clean close") {
  CHECK_FALSE(Application::create({}));
  for (unsigned i = 0; i < 2; ++i) {
    auto app = create_window();
    REQUIRE(app);
    CHECK_FALSE(create_window());
    CHECK((*app)->input().width == 640);
    CHECK((*app)->input().height == 448);
    SDL_Event close{};
    close.type = SDL_QUIT;
    push(close);
    REQUIRE((*app)->run());
    CHECK_FALSE((*app)->run());
  }
  CHECK(SDL_WasInit(SDL_INIT_VIDEO) == 0);
}

TEST_CASE("Window close cooperatively stops and joins the execution owner") {
  auto app = create_window();
  REQUIRE(app);
  const auto id = created_window_id();
  REQUIRE(id != 0);
  SDL_Event close{};
  close.type = SDL_WINDOWEVENT;
  close.window.windowID = id;
  close.window.event = SDL_WINDOWEVENT_CLOSE;
  push(close);
  struct Task {
    std::thread::id main = std::this_thread::get_id(), worker;
    bool stopped{}, released{};
    static void execute(void *p, const ExecutionContext &context) {
      auto &task = *static_cast<Task *>(p);
      task.worker = std::this_thread::get_id();
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!context.stop.stop_requested() &&
             std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      task.stopped = context.stop.stop_requested();
      task.released = true;
    }
  } task;
  REQUIRE((*app)->run({&task, Task::execute}));
  CHECK(task.worker != task.main);
  CHECK(task.stopped);
  CHECK(task.released);
  CHECK(SDL_WasInit(SDL_INIT_VIDEO) != 0);
}

TEST_CASE("EE startup drains Runtime coroutine tasks on its execution owner") {
  auto app = create_window();
  REQUIRE(app);
  struct Startup {
    std::thread::id main = std::this_thread::get_id(), worker;
    unsigned completed{}, released{};
    bool posted = true, returned{}, ownership = true;
    static reemotion::support::coroutine::Task
    followup(Startup &startup, const ExecutionContext &context) {
      struct Cleanup {
        Startup &startup;
        ~Cleanup() { ++startup.released; }
      } cleanup{startup};
      startup.ownership &=
          startup.returned && startup.worker == std::this_thread::get_id();
      CHECK(co_await context.scheduler.sleep(std::chrono::nanoseconds::zero()));
      CHECK(co_await context.scheduler.sleep(std::chrono::milliseconds(1)));
      const auto input = context.input();
      startup.ownership &= startup.worker == std::this_thread::get_id() &&
                           input.width == 640 && input.height == 448;
      ++startup.completed;
    }
    static void execute(void *p, const ExecutionContext &context) {
      auto &startup = *static_cast<Startup *>(p);
      startup.worker = std::this_thread::get_id();
      startup.posted &=
          bool(context.scheduler.post(followup(startup, context)));
      startup.posted &=
          bool(context.scheduler.post(followup(startup, context)));
      startup.returned = true;
    }
  } startup;
  REQUIRE((*app)->run({&startup, Startup::execute}));
  CHECK(startup.worker != startup.main);
  CHECK(startup.posted);
  CHECK(startup.returned);
  CHECK(startup.ownership);
  CHECK(startup.completed == 2);
  CHECK(startup.released == 2);
  CHECK(SDL_WasInit(SDL_INIT_VIDEO) != 0);
}

TEST_CASE("EE startup cancellation remains bound while Runtime tasks drain") {
  auto app = create_window();
  REQUIRE(app);
  struct Startup {
    std::promise<void> started;
    bool posted{}, cancelled{}, cleaned{};
    static reemotion::support::coroutine::Task
    wait(Startup &startup, const ExecutionContext &context) {
      startup.started.set_value();
      const auto result =
          co_await context.scheduler.sleep(std::chrono::hours(1));
      startup.cancelled =
          !result && result.error().code == std::errc::operation_canceled &&
          context.stop.stop_requested();
      CHECK_FALSE(
          co_await context.scheduler.sleep(std::chrono::nanoseconds::zero()));
      startup.cleaned = true;
    }
    static void execute(void *p, const ExecutionContext &context) {
      auto &startup = *static_cast<Startup *>(p);
      startup.posted = bool(context.scheduler.post(wait(startup, context)));
    }
  } startup;
  auto started = startup.started.get_future();
  std::thread cancellation([&] {
    started.wait();
    (*app)->request_stop();
  });
  const auto result = (*app)->run({&startup, Startup::execute});
  cancellation.join();
  REQUIRE(result);
  CHECK(startup.posted);
  CHECK(startup.cancelled);
  CHECK(startup.cleaned);
}

TEST_CASE("EE startup publishes cancellation even when stopped before run") {
  auto app = create_window();
  REQUIRE(app);
  (*app)->request_stop();
  struct Startup {
    bool entered{}, cancelled{}, rejected{}, child{};
    static reemotion::support::coroutine::Task followup(Startup &startup) {
      startup.child = true;
      co_return;
    }
    static void execute(void *p, const ExecutionContext &context) {
      auto &startup = *static_cast<Startup *>(p);
      startup.entered = true;
      startup.cancelled =
          context.stop.stop_requested() && context.scheduler.stop_requested();
      const auto result = context.scheduler.post(followup(startup));
      startup.rejected =
          !result && result.error().code == std::errc::operation_canceled;
    }
  } startup;
  REQUIRE((*app)->run({&startup, Startup::execute}));
  CHECK(startup.entered);
  CHECK(startup.cancelled);
  CHECK(startup.rejected);
  CHECK_FALSE(startup.child);
}

TEST_CASE(
    "SDL main thread publishes input snapshots without guest CPU access") {
  auto app = create_window();
  REQUIRE(app);
  const auto id = created_window_id();
  REQUIRE(id != 0);
  SDL_Event event{};
  event.type = SDL_WINDOWEVENT;
  event.window.windowID = id;
  event.window.event = SDL_WINDOWEVENT_SIZE_CHANGED;
  event.window.data1 = 800;
  event.window.data2 = 600;
  push(event);
  event.window.event = SDL_WINDOWEVENT_FOCUS_GAINED;
  push(event);
  event = {};
  event.type = SDL_KEYDOWN;
  event.key.windowID = id;
  event.key.keysym.scancode = SDL_SCANCODE_A;
  push(event);
  event = {};
  event.type = SDL_MOUSEMOTION;
  event.motion.windowID = id;
  event.motion.x = 23;
  event.motion.y = 41;
  event.motion.state = SDL_BUTTON_LMASK;
  push(event);
  struct Task {
    bool received{}, consistent{}, released{};
    Uint32 window{};
    reemotion::runtime::PadInput pad{};
    static void execute(void *p, const ExecutionContext &context) {
      auto &task = *static_cast<Task *>(p);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      do {
        const auto input = context.input();
        if (input.width == 800 && input.height == 600 &&
            input.keys[SDL_SCANCODE_A] && input.mouse_x == 23 &&
            input.mouse_y == 41 && input.mouse_buttons == SDL_BUTTON_LMASK) {
          task.received = true;
          task.pad = context.pad_input();
          task.consistent = task.pad.pressed == keyboard_pad(input).pressed &&
                            context.pad_input().pressed == 0x8000;
          SDL_Event focus{};
          focus.type = SDL_WINDOWEVENT;
          focus.window.windowID = task.window;
          focus.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
          if (SDL_PushEvent(&focus) != 1)
            return;
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } while (std::chrono::steady_clock::now() < deadline);
      if (!task.received)
        return;
      do {
        const auto pad = context.pad_input();
        if (pad.connected && !pad.pressed) {
          const auto released = context.input();
          task.released = !released.focused && !released.keys[SDL_SCANCODE_A] &&
                          context.pad_input().pressed == 0;
          return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } while (std::chrono::steady_clock::now() < deadline);
    }
  } task;
  task.window = id;
  REQUIRE((*app)->run({&task, Task::execute}));
  CHECK(task.received);
  CHECK(task.consistent);
  CHECK(task.released);
  CHECK(task.pad.connected);
  CHECK(task.pad.pressed == 0x8000); // SDL A -> guest Square on EE owner.
}

TEST_CASE("Lost focus clears held keys and buttons") {
  auto app = create_window();
  REQUIRE(app);
  const auto id = created_window_id();
  REQUIRE(id != 0);
  SDL_Event key{};
  key.type = SDL_KEYDOWN;
  key.key.windowID = id;
  key.key.keysym.scancode = SDL_SCANCODE_A;
  push(key);
  SDL_Event mouse{};
  mouse.type = SDL_MOUSEBUTTONDOWN;
  mouse.button.windowID = id;
  mouse.button.button = SDL_BUTTON_LEFT;
  push(mouse);
  SDL_Event focus{};
  focus.type = SDL_WINDOWEVENT;
  focus.window.windowID = id;
  focus.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
  push(focus);
  SDL_Event close{};
  close.type = SDL_QUIT;
  push(close);
  REQUIRE((*app)->run());
  CHECK_FALSE((*app)->input().focused);
  CHECK_FALSE((*app)->input().keys[SDL_SCANCODE_A]);
  CHECK((*app)->input().mouse_buttons == 0);
}

TEST_CASE(
    "Routed arrow key-down repairs stale window focus in the pad snapshot") {
  for (const auto [key, expected] :
       {std::pair{SDL_SCANCODE_UP, 0x10u}, std::pair{SDL_SCANCODE_RIGHT, 0x20u},
        std::pair{SDL_SCANCODE_DOWN, 0x40u},
        std::pair{SDL_SCANCODE_LEFT, 0x80u}}) {
    auto app = create_window();
    REQUIRE(app);
    const auto id = created_window_id();
    REQUIRE(id != 0);
    SDL_Event event{};
    event.type = SDL_WINDOWEVENT;
    event.window.windowID = id;
    event.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    push(event);
    event = {};
    event.type = SDL_KEYDOWN;
    event.key.windowID = id;
    event.key.keysym.scancode = key;
    push(event);
    struct Task {
      unsigned expected{};
      bool received{};
      static void execute(void *p, const ExecutionContext &context) {
        auto &task = *static_cast<Task *>(p);
        const auto end =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!context.stop.stop_requested() &&
               std::chrono::steady_clock::now() < end) {
          if (context.pad_input().pressed == task.expected) {
            task.received = context.input().focused;
            return;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
    } task{expected};
    REQUIRE((*app)->run({&task, Task::execute}));
    CHECK(task.received);
  }
}

TEST_CASE("Synthetic key release after focus loss cannot restore pad focus") {
  auto app = create_window();
  REQUIRE(app);
  const auto id = created_window_id();
  REQUIRE(id != 0);
  SDL_Event event{};
  event.type = SDL_WINDOWEVENT;
  event.window.windowID = id;
  event.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
  push(event);
  event = {};
  event.type = SDL_KEYUP;
  event.key.windowID = id;
  event.key.keysym.scancode = SDL_SCANCODE_UP;
  push(event);
  event = {};
  event.type = SDL_QUIT;
  push(event);
  REQUIRE((*app)->run());
  CHECK_FALSE((*app)->input().focused);
  CHECK(keyboard_pad((*app)->input()).pressed == 0);
}

TEST_CASE("A complete tap in one SDL batch survives until a real pad query") {
  auto app = create_window();
  REQUIRE(app);
  const auto id = created_window_id();
  REQUIRE(id != 0);
  SDL_Event event{};
  event.type = SDL_KEYDOWN;
  event.key.windowID = id;
  event.key.keysym.scancode = SDL_SCANCODE_UP;
  push(event);
  event.type = SDL_KEYUP;
  push(event);
  struct Task {
    bool received{}, intact{};
    static void execute(void *p, const ExecutionContext &context) {
      auto &task = *static_cast<Task *>(p);
      const auto end =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (std::chrono::steady_clock::now() < end) {
        const auto input = context.pad_input();
        if (input.press_counts[4] == 1 && !input.pressed) {
          reemotion::runtime::IopPad pad;
          pad.set_input(input);
          pad.set_input(input); // Repeated owner samples must not replay taps.
          std::array<std::byte, 5> request{std::byte{1}, std::byte{0x42}};
          std::array<std::byte, 5> response{};
          task.received = pad.exchange(request, response) == 0;
          task.intact =
              response == std::array<std::byte, 5>{
                              std::byte{0xff}, std::byte{0x41}, std::byte{0x5a},
                              std::byte{0xef}, std::byte{0xff}};
          task.intact &= pad.exchange(request, response) == 0 &&
                         response[3] == std::byte{0xff};
          return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
  } task;
  REQUIRE((*app)->run({&task, Task::execute}));
  CHECK(task.received);
  CHECK(task.intact);
}

TEST_CASE(
    "Standalone run driver forwards caller cancellation and releases SDL") {
  std::stop_source stop;
  stop.request_stop();
  reemotion::runtime::SerialOptions execution;
  execution.stop = stop.get_token();
  WindowOptions window;
  window.graphics = false;
  window.enabled = true;
  auto config =
      reemotion::runtime::LaunchConfig::create("", execution, "data", window);
  REQUIRE(config);
  std::ostringstream output, diagnostics;
  CHECK(reemotion::driver::run_package(*config, output, diagnostics) == 0);
  CHECK(output.str().empty());
  CHECK(diagnostics.str().empty());
  CHECK(SDL_WasInit(SDL_INIT_VIDEO) == 0);
}

TEST_CASE("SDL event batches publish coherent input during a motion flood") {
  auto app = create_window();
  REQUIRE(app);
  const auto id = created_window_id();
  REQUIRE(id != 0);
  constexpr int count = 4096;
  for (int i = 1; i <= count; ++i) {
    SDL_Event motion{};
    motion.type = SDL_MOUSEMOTION;
    motion.motion.windowID = id;
    motion.motion.x = i;
    motion.motion.y = -i;
    motion.motion.state = SDL_BUTTON_RMASK;
    push(motion);
  }
  struct Task {
    bool intact = true, received{};
    static void execute(void *p, const ExecutionContext &context) {
      auto &task = *static_cast<Task *>(p);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(10);
      do {
        const auto input = context.input();
        if (input.mouse_buttons == SDL_BUTTON_RMASK) {
          task.intact &= input.mouse_y == -input.mouse_x;
          if (input.mouse_x == count) {
            task.received = true;
            return;
          }
        }
        std::this_thread::yield();
      } while (std::chrono::steady_clock::now() < deadline);
    }
  } task;
  REQUIRE((*app)->run({&task, Task::execute}));
  CHECK(task.intact);
  CHECK(task.received);
}

TEST_CASE("SDL host loop observes worker stop and completion when wake events "
          "are filtered") {
  auto app = create_window();
  REQUIRE(app);
  SDL_SetEventFilter(
      [](void *, SDL_Event *event) -> int {
        return event->type < SDL_USEREVENT;
      },
      nullptr);
  struct Task {
    bool stopped{};
    static void execute(void *p, const ExecutionContext &context) {
      context.application.request_stop();
      static_cast<Task *>(p)->stopped = context.stop.stop_requested();
    }
  } task;
  const auto result = (*app)->run({&task, Task::execute});
  SDL_SetEventFilter(nullptr, nullptr);
  REQUIRE(result);
  CHECK(task.stopped);
  CHECK_FALSE((*app)->run());
}

TEST_CASE(
    "SDL host loop joins the real serial package worker in both engines") {
  const char *path = std::getenv("REEMOTION_TEST_HOST_ELF");
  if (!path)
    return; // The isolated TSAN route intentionally runs no guest fixtures.
  for (auto engine : {reemotion::runtime::SerialEngine::automatic,
                      reemotion::runtime::SerialEngine::interpreter}) {
    reemotion::runtime::SerialOptions execution;
    execution.engine = engine;
    WindowOptions window;
    window.enabled = true;
    window.graphics = false;
    auto config = reemotion::runtime::LaunchConfig::create(path, execution,
                                                           "data", window);
    REQUIRE(config);
    std::ostringstream output, diagnostics;
    CHECK(reemotion::driver::run_package(*config, output, diagnostics) == 0);
    CHECK(output.str() == "Hello ReEmotion!\r\n");
    CHECK(diagnostics.str().empty());
    CHECK(SDL_WasInit(SDL_INIT_VIDEO) == 0);
  }
}

TEST_CASE(
    "SDL audio callback owns its lifetime independently of the EE worker") {
  const auto *driver = SDL_getenv("SDL_AUDIODRIVER");
  if (!driver || std::string_view(driver) != "dummy")
    return;
  auto app = create_window();
  REQUIRE(app);
  auto audio = (*app)->enable_audio();
  REQUIRE(audio);
  std::array<std::int16_t, 512> samples{};
  samples.fill(123);
  REQUIRE(audio->push(samples));
  (*app)->request_stop();
  REQUIRE((*app)->run());
  app->reset();
  CHECK(SDL_WasInit(SDL_INIT_AUDIO) == 0);
}

TEST_CASE("SDL Pause key ignores repeats and paused input does not queue guest "
          "presses") {
  auto app = create_window();
  REQUIRE(app);
  const auto id = created_window_id();
  REQUIRE(id != 0);
  struct State {
    Uint32 id;
    bool observed{};
    static void execute(void *p, const ExecutionContext &context) {
      auto &s = *static_cast<State *>(p);
      SDL_Event event{};
      event.type = SDL_KEYDOWN;
      event.key.windowID = s.id;
      event.key.keysym.scancode = SDL_SCANCODE_PAUSE;
      CHECK(SDL_PushEvent(&event) == 1);
      event.key.repeat = 1;
      CHECK(SDL_PushEvent(&event) == 1);
      event.key.repeat = 0;
      event.key.keysym.scancode = SDL_SCANCODE_DOWN;
      CHECK(SDL_PushEvent(&event) == 1);
      event.type = SDL_WINDOWEVENT;
      event.window.windowID = s.id;
      event.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
      CHECK(SDL_PushEvent(&event) == 1);
      const auto end =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (std::chrono::steady_clock::now() < end &&
             !context.stop.stop_requested()) {
        const auto input = context.input();
        if (context.application.pause_requested() &&
            input.input_reset_generation > 0) {
          s.observed = true;
          CHECK(!context.application.paused());
          CHECK(input.pad_press_counts == std::array<std::uint32_t, 16>{});
          break;
        }
        std::this_thread::yield();
      }
    }
  } state{id};
  REQUIRE((*app)->run({&state, State::execute}));
  CHECK(state.observed);
  CHECK((*app)->pause_requested());
  CHECK_FALSE((*app)->input().keys[SDL_SCANCODE_PAUSE]);
}

TEST_CASE("SDL host runs and resumes a pre-paused real Runtime package") {
  const char *path = std::getenv("REEMOTION_TEST_HOST_ELF");
  if (!path)
    return; // Guest-free TSAN route covers the notification/owner protocol
            // separately.
  for (auto engine : {reemotion::runtime::SerialEngine::automatic,
                      reemotion::runtime::SerialEngine::interpreter}) {
    reemotion::runtime::ExecutionControl control;
    control.set_paused(true);
    reemotion::runtime::SerialOptions execution;
    execution.engine = engine;
    execution.control = &control;
    WindowOptions window;
    window.enabled = true;
    window.graphics = false;
    auto config = reemotion::runtime::LaunchConfig::create(path, execution,
                                                           "data", window);
    REQUIRE(config);
    std::atomic<bool> confirmed{};
    std::thread controller([&] {
      const auto end =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!control.paused() &&
             !reemotion::runtime::detail::ControlAccess::finished(control) &&
             std::chrono::steady_clock::now() < end)
        std::this_thread::yield();
      confirmed.store(control.paused());
      control.set_paused(false);
    });
    std::ostringstream output, diagnostics;
    const auto status =
        reemotion::driver::run_package(*config, output, diagnostics);
    controller.join();
    CHECK(confirmed.load());
    CHECK(status == 0);
    CHECK(output.str() == "Hello ReEmotion!\r\n");
    CHECK(diagnostics.str().empty());
    CHECK(reemotion::runtime::detail::ControlAccess::finished(control));
  }
}
