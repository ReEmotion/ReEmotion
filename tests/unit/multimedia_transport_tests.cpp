#include "../support/audio_wave.hpp"
#include "iop_hardware.hpp"
#include "multimedia_transport_internal.hpp"
#include "reemotion/runtime/ee_devices.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <doctest/doctest.h>
#include <fstream>
#include <latch>
#include <thread>
#include <vector>

namespace reemotion::runtime::detail {
struct MultimediaTransportTestAccess {
  static bool capture(MultimediaTransport &t,
                      std::array<std::byte, 4096> &bytes) {
    MultimediaTransport::Impl::Message message;
    if (!t.impl_->commands.try_pop(message))
      return false;
    bytes = message.bytes;
    return true;
  }
  static void fill_commands(MultimediaTransport &t) {
    MultimediaTransport::Impl::Message m;
    for (unsigned i = 0; i < 8; ++i)
      REQUIRE(t.impl_->commands.try_push(m));
  }
  static bool owner_waiting(MultimediaTransport &t) {
    return t.impl_->owner_wake.waiters.load() != 0;
  }
  static bool notification_before_wait(MultimediaTransport &t) {
    auto &s = *t.impl_;
    const auto seen = s.owner_wake.ticket();
    s.owner_wake.signal();
    s.owner_wake.wait(seen, s.stopped);
    return true;
  }
  static pthread_t thread(MultimediaTransport &t) { return t.impl_->thread; }
  static auto unstarted() {
    return std::unique_ptr<MultimediaTransport>(
        new MultimediaTransport(std::make_unique<MultimediaTransport::Impl>()));
  }
};
} // namespace reemotion::runtime::detail

namespace {
using namespace reemotion;
using namespace reemotion::runtime::detail;
auto session() {
  auto created = MultimediaTransport::create();
  REQUIRE(created);
  return std::move(*created);
}
} // namespace

TEST_CASE(
    "Multimedia worker owns sound state and rejects another endpoint thread") {
  auto transport = session();
  unsigned value = 0x55555555;
  REQUIRE(transport->read(0x1f90019a, 2, value) == 0);
  CHECK(value == 0);
  CHECK_FALSE(::pthread_equal(MultimediaTransportTestAccess::thread(*transport),
                              ::pthread_self()));
  char name[16]{};
  REQUIRE(
      ::pthread_getname_np(MultimediaTransportTestAccess::thread(*transport),
                           name, sizeof name) == 0);
  CHECK(std::string(name) == "reemotion-media");
  std::uint32_t status{};
  std::thread wrong_owner([&] {
    value = 0x55555555;
    status = transport->read(0x1f90019a, 2, value);
  });
  wrong_owner.join();
  CHECK(status == REEMOTION_RUNTIME_HOST_FAILURE);
  CHECK(value == 0x55555555);
  REQUIRE(transport->write(0x1f90019a, 2, 0xc020) == 0);
  REQUIRE(transport->read(0x1f90019a, 2, value) == 0);
  CHECK(value == 0xc020);
}

TEST_CASE("Multimedia copied DMA preserves every byte through wrap and reset") {
  auto transport = session();
  REQUIRE(transport->write(0x1f90019a, 2, 0xc020) == 0);
  REQUIRE(transport->write(0x1f9001a8, 2, 15) == 0);
  REQUIRE(transport->write(0x1f9001aa, 2, 0xffff) == 0);
  std::array<std::byte, 4096> source;
  for (unsigned i = 0; i < source.size(); ++i)
    source[i] = std::byte(i % 251);
  unsigned consumed{};
  REQUIRE(transport->dma(0, true, source, consumed) == 0);
  CHECK(consumed == 4096);
  source.fill(std::byte{0xaa}); // The accepted data is owned by sound RAM.
  REQUIRE(transport->write(0x1f90059a, 2, 0xc030) == 0);
  REQUIRE(transport->write(0x1f9005a8, 2, 15) == 0);
  REQUIRE(transport->write(0x1f9005aa, 2, 0xffff) == 0);
  std::array<std::byte, 4096> actual;
  actual.fill(std::byte{0x55});
  REQUIRE(transport->dma(1, false, actual, consumed) == 0);
  CHECK(consumed == 4096);
  for (unsigned i = 0; i < actual.size(); ++i)
    CHECK(actual[i] == std::byte(i % 251));
  REQUIRE(transport->reset() == 0);
  REQUIRE(transport->dma(1, false, actual, consumed) == 0);
  CHECK(consumed == 0); // Reset transfer mode is stopped.
  REQUIRE(transport->write(0x1f90059a, 2, 0xc030) == 0);
  REQUIRE(transport->dma(1, false, actual, consumed) == 0);
  for (auto byte : actual)
    CHECK(byte == std::byte{});
}

TEST_CASE("Multimedia idle notifications and stop do not strand waiters") {
  auto transport = session();
  for (unsigned i = 0; i < 512; ++i) {
    REQUIRE(transport->write(0x1f900180, 2, i) == 0);
    unsigned value{};
    REQUIRE(transport->read(0x1f900180, 2, value) == 0);
    CHECK(value == i);
    if (i % 7 == 0)
      std::this_thread::yield();
  }
  std::thread stopper([&] {
    transport->stop();
    transport->stop();
  });
  stopper.join();
  unsigned value = 0x55555555;
  CHECK(transport->read(0x1f900180, 2, value) ==
        REEMOTION_RUNTIME_HOST_FAILURE);
  CHECK(value == 0x55555555);
  CHECK(transport->reset() == REEMOTION_RUNTIME_HOST_FAILURE);
}

TEST_CASE("Multimedia stop wakes a request awaiting its unpublished reply") {
  auto transport = MultimediaTransportTestAccess::unstarted();
  std::array<std::byte, 4096> source, captured{};
  for (unsigned i = 0; i < source.size(); ++i)
    source[i] = std::byte(i % 251);
  unsigned status{}, consumed = 99;
  std::thread caller(
      [&] { status = transport->dma(0, true, source, consumed); });
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  bool published{};
  while (!(published =
               MultimediaTransportTestAccess::capture(*transport, captured)) &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  // Stop and join before assertions, including when publication times out.
  transport->stop();
  caller.join();
  REQUIRE(published);
  source.fill(std::byte{0xaa});
  for (unsigned i = 0; i < captured.size(); ++i)
    CHECK(captured[i] == std::byte(i % 251));
  CHECK(status == REEMOTION_RUNTIME_HOST_FAILURE);
  CHECK(consumed == 0);
}

TEST_CASE("Audio buffer bounds, partial callback reads and reset discard") {
  runtime::AudioBuffer audio;
  std::array<std::int16_t, 512> pcm;
  for (unsigned i = 0; i < pcm.size(); ++i)
    pcm[i] = i - 256;
  for (unsigned i = 0; i < 32; ++i)
    REQUIRE(audio.push(pcm));
  CHECK_FALSE(audio.push(pcm));
  std::array<std::int16_t, 128> out{};
  audio.read(out);
  for (unsigned i = 0; i < out.size(); ++i)
    CHECK(out[i] == pcm[i]);
  audio.read(out);
  for (unsigned i = 0; i < out.size(); ++i)
    CHECK(out[i] == pcm[i + 128]);
  audio.reset();
  audio.read(out);
  for (auto sample : out)
    CHECK(sample == 0);
  REQUIRE(audio.push(pcm));
  audio.read(out);
  for (unsigned i = 0; i < out.size(); ++i)
    CHECK(out[i] == pcm[i]);
}

TEST_CASE(
    "Audio capture distinguishes published samples from underrun silence") {
  runtime::AudioBuffer audio;
  std::array<std::int16_t, 512> samples{};
  samples.fill(77);
  CHECK(audio.read_available(samples) == 0);
  CHECK(samples.front() ==
        77); // No manufactured samples in an offline capture.
  std::array<std::int16_t, 6> source{1, -2, 3, -4, 5, -6};
  REQUIRE(audio.push(source));
  REQUIRE(audio.read_available(std::span(samples).first(2)) == 2);
  CHECK(samples[0] == 1);
  CHECK(samples[1] == -2);
  REQUIRE(audio.read_available(samples) == 4);
  CHECK(samples[0] == 3);
  CHECK(samples[3] == -6);
  CHECK(samples[4] == 77);
  CHECK(audio.read_available(samples) == 0);
  REQUIRE(audio.push(source));
  audio.reset();
  CHECK(audio.read_available(samples) == 0);
}

TEST_CASE(
    "SPU controlled recordings preserve stereo pitch and envelope input") {
  const char *directory = std::getenv("REEMOTION_TEST_AUDIO_EXPORT");
  for (unsigned variant = 0; variant < 3; ++variant) {
    const std::string name = variant == 0   ? "adpcm-stereo"
                             : variant == 1 ? "pitch-envelope"
                                            : "dual-core";
    std::optional<test::AudioWave> recording;
    std::ofstream trace, observations;
    if (directory) {
      const auto root = std::filesystem::path(directory);
      std::filesystem::create_directories(root);
      recording.emplace(root / (name + ".reemotion.wav"));
      trace.open(root / (name + ".spu"), std::ios::binary);
      observations.open(root / (name + ".reemotion.txt"));
      trace.write("REAUD001", 8);
    }
    auto event = [&](unsigned kind, unsigned address, unsigned value,
                     unsigned size) {
      if (!directory)
        return;
      for (auto field : {kind, address, value, size})
        for (unsigned i = 0; i < 4; ++i)
          trace.put(static_cast<char>(field >> (8 * i)));
    };
    auto audio = std::make_shared<runtime::AudioBuffer>();
    auto created = MultimediaTransport::create(audio);
    REQUIRE(created);
    auto &worker = **created;
    auto write = [&](unsigned address, unsigned value) {
      event(1, address, value, 0);
      REQUIRE(worker.write(address, 2, value) == 0);
    };
    for (unsigned core = 0; core < (variant == 2 ? 2u : 1u); ++core) {
      const auto base = 0x1f900000 + core * 0x400;
      write(base + 0x19a, 0x8020);
      write(base + 0x1aa,
            0x2000 + core * 0x100); // Shared RAM; distinct inputs.
      std::array<std::byte, 32> sample{};
      for (unsigned block = 0; block < 2; ++block) {
        sample[block * 16] = std::byte{0x04};  // Predictor0, shift4.
        sample[block * 16 + 1] = std::byte{3}; // End and repeat.
        for (unsigned i = 0; i < 14; ++i) {
          const auto nibble = (i + core * 3) & 15;
          sample[block * 16 + 2 + i] = std::byte(nibble | nibble << 4);
        }
      }
      event(2, core, 1, sample.size());
      if (directory)
        trace.write(reinterpret_cast<const char *>(sample.data()),
                    sample.size());
      unsigned consumed{};
      REQUIRE(worker.dma(core, true, sample, consumed) == 0);
      REQUIRE(consumed == sample.size());
      if (directory)
        observations << "dma " << consumed << '\n';
      write(base + 0x1c2, 0x2000 + core * 0x100);
      write(base + 0x1c6, 0x2000 + core * 0x100);
      write(base, core ? 0x1000 : 0x3fff);
      write(base + 2, core ? 0x3fff : 0x1800);
      write(base + 4, core ? 0x0800 : 0x1000);
      write(base + 6, 0x000f);
      write(base + 8, 0x0010);
      write(base + 0x1a0, 1);
    }
    std::array<std::int16_t, 512> pcm{};
    std::uint64_t nonzero{};
    for (unsigned block = 0; block < 192; ++block) {
      if (variant == 1 && block == 64)
        write(0x1f900004, 0x0800);
      if (variant == 1 && block == 128)
        write(0x1f9001a4, 1);
      event(3, 0, 0, 256);
      unsigned irq{};
      REQUIRE(worker.render(256, irq) == 0);
      REQUIRE(audio->read_available(pcm) == pcm.size());
      nonzero +=
          std::count_if(pcm.begin(), pcm.end(), [](auto x) { return x; });
      if (recording)
        REQUIRE(recording->append(pcm));
      if (block % 32 == 0) {
        for (auto address : {0x1f90000au, 0x1f9001cau, 0x1f900340u}) {
          event(4, address, 0, 0);
          unsigned value{};
          REQUIRE(worker.read(address, 2, value) == 0);
          if (address == 0x1f9001ca && block == 0)
            CHECK(value ==
                  0x2001); // Live reader address, never the reset mirror.
          if (directory)
            observations << "read " << std::hex << address << ' ' << value
                         << std::dec << '\n';
        }
      }
    }
    CHECK(nonzero > 1024);
    if (recording) {
      CHECK(recording->frames() == 49152);
      CHECK(recording->finish());
      CHECK(trace.good());
      CHECK(observations.good());
    }
  }
}

TEST_CASE(
    "Extracted SPU voice renders actual ADPCM with split-invariant output") {
  auto first = std::make_unique<Spu2>(), second = std::make_unique<Spu2>();
  for (auto *sound : {first.get(), second.get()}) {
    REQUIRE(sound->write(0x1f90019a, 2, 0x8020) == 0);
    REQUIRE(sound->write(0x1f9001aa, 2, 0x1000) == 0); // byte0x2000
    std::array<std::byte, 32> sample{};
    sample[0] = std::byte{0x0c};
    sample[1] = std::byte{3};
    std::fill(sample.begin() + 2, sample.begin() + 16, std::byte{0x77});
    sample[16] = std::byte{0x0c};
    sample[17] = std::byte{3};
    std::fill(sample.begin() + 18, sample.end(), std::byte{0x77});
    unsigned consumed{};
    REQUIRE(sound->dma(0, true, sample, consumed) == 0);
    REQUIRE(consumed == 32);
    REQUIRE(sound->write(0x1f9001c2, 2, 0x1000) == 0);
    REQUIRE(sound->write(0x1f9001c6, 2, 0x1000) == 0);
    REQUIRE(sound->write(0x1f900000, 2, 0x3fff) == 0);
    REQUIRE(sound->write(0x1f900002, 2, 0x3fff) == 0);
    REQUIRE(sound->write(0x1f900004, 2, 0x1000) == 0);
    REQUIRE(sound->write(0x1f900006, 2, 0x000f) == 0);
    REQUIRE(sound->write(0x1f900008, 2, 0) == 0);
    REQUIRE(sound->write(0x1f9001a0, 2, 1) == 0);
  }
  std::array<std::int16_t, 512> one{}, split{};
  first->render(one);
  second->render(std::span(split).first(128));
  second->render(std::span(split).subspan(128));
  CHECK(one == split);
  CHECK(std::any_of(one.begin(), one.end(), [](auto s) { return s != 0; }));
  for (unsigned i = 0; i < 256; ++i)
    CHECK(one[i * 2] == one[i * 2 + 1]);
}

TEST_CASE(
    "Audio worker publishes bounded real PCM blocks and reset revokes them") {
  auto audio = std::make_shared<runtime::AudioBuffer>();
  auto worker = MultimediaTransport::create(audio);
  REQUIRE(worker);
  unsigned irq = 99;
  REQUIRE((*worker)->render(257, irq) == 3);
  REQUIRE((*worker)->render(128, irq) == 0);
  REQUIRE((*worker)->render(128, irq) == 0);
  CHECK(irq == 0);
  std::array<std::int16_t, 512> pcm;
  pcm.fill(123);
  audio->read(pcm);
  CHECK(std::all_of(pcm.begin(), pcm.end(), [](auto x) { return x == 0; }));
  REQUIRE((*worker)->reset() == 0);
  pcm.fill(123);
  audio->read(pcm);
  CHECK(std::all_of(pcm.begin(), pcm.end(), [](auto x) { return x == 0; }));
}

TEST_CASE(
    "SPU block PCM DMA applies real backpressure until sample consumption") {
  auto sound = std::make_unique<Spu2>();
  REQUIRE(sound->write(0x1f90019a, 2, 0x8020) == 0);
  REQUIRE(sound->write(0x1f9001b0, 2, 1) == 0);
  std::array<std::byte, 4096> pcm{};
  for (unsigned i = 0; i < pcm.size(); i += 2) {
    pcm[i] = std::byte{0x10};
    pcm[i + 1] = std::byte{0x10};
  }
  unsigned consumed{};
  REQUIRE(sound->dma(0, true, pcm, consumed) == 0);
  CHECK(consumed == 1024);
  REQUIRE(sound->dma(0, true, pcm, consumed) == 0);
  CHECK(consumed == 0);
  std::array<std::int16_t, 512> samples{};
  sound->render(samples);
  CHECK(std::any_of(samples.begin(), samples.end(),
                    [](auto s) { return s != 0; }));
  REQUIRE(sound->dma(0, true, pcm, consumed) == 0);
  CHECK(consumed == 1024);
}

TEST_CASE(
    "Audio sample deadlines preserve IOP fractional time and DMA identity") {
  runtime::IopHardware hardware;
  REQUIRE(hardware.initialize());
  std::array<std::byte, 16> ram{};
  REQUIRE(hardware.write(0x1f90019a, 2, 0x8020, 100) == 0);
  CHECK(hardware.dma_deadline() == 0);
  CHECK(hardware.next_event() == 196708);
  REQUIRE(hardware.advance_dma(867, ram) == 0); // 767ticks, no complete sample.
  CHECK(hardware.next_event() == 196708);
  REQUIRE(hardware.advance_dma(868, ram) == 0);
  CHECK(hardware.next_event() == 197476); // Exactly one sample advanced.
  REQUIRE(hardware.write(0x1f90019a, 2, 0x8060, 868) == 0);
  CHECK(hardware.next_event() == 1636); // IRQ-enabled sample-sized deadline.
  REQUIRE(hardware.write(0x1f90019a, 2, 0x8020, 868) == 0);
  CHECK(hardware.next_event() == 197476);
  hardware.reset();
  CHECK(hardware.next_event() == 0);
}

TEST_CASE(
    "Multimedia stop releases a full command queue and registered waits") {
  auto t = MultimediaTransportTestAccess::unstarted();
  CHECK(MultimediaTransportTestAccess::notification_before_wait(*t));
  MultimediaTransportTestAccess::fill_commands(*t);
  unsigned status{};
  std::thread owner([&] {
    unsigned value{};
    status = t->read(0x1f90019a, 2, value);
  });
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!MultimediaTransportTestAccess::owner_waiting(*t) &&
         std::chrono::steady_clock::now() < end)
    std::this_thread::yield();
  const bool waiting = MultimediaTransportTestAccess::owner_waiting(*t);
  t->stop();
  owner.join();
  CHECK(waiting);
  CHECK(status == 4);
}

TEST_CASE("EE owned SPU2 runs DMA and PCM without a live multimedia worker") {
  auto audio = std::make_shared<runtime::AudioBuffer>();
  auto hw = std::make_unique<runtime::IopHardware>();
  REQUIRE(hw->initialize(audio));
  REQUIRE(hw->write(0x1f90019a, 2, 0x8020) == 0);
  hw->dma_configuration[4] = 8;
  std::array<std::byte, 4096> ram{};
  ram[0] = std::byte{0x34};
  ram[1] = std::byte{0x12};
  REQUIRE(hw->configure_slice(4, 0, 1, 1, 1));
  REQUIRE(hw->start_dma(4, 0) == 0);
  REQUIRE(hw->advance_dma(1024, ram) == 0);
  REQUIRE(hw->write(0x1f9001a8, 2, 0, 1024) == 0);
  REQUIRE(hw->write(0x1f9001aa, 2, 0, 1024) == 0);
  REQUIRE(hw->write(0x1f90019a, 2, 0x8030, 1024) == 0);
  unsigned word{};
  REQUIRE(hw->read(0x1f9001ac, 2, word, 1024) == 0);
  CHECK(word == 0x1234);
  REQUIRE(hw->advance_dma(1024 + 768 * 256, ram) == 0);
  std::array<std::int16_t, 512> samples{};
  CHECK(audio->read_available(samples) == samples.size());
  hw->reset();
  REQUIRE(hw->read(0x1f90019a, 2, word) == 0);
  CHECK(word == 0);
  hw->finish();
  CHECK(hw->write(0x1f90019a, 2, 0x8000) == 4);
}

TEST_CASE("Terminal sound teardown preserves queued PCM while guest reset "
          "revokes it") {
  for (bool terminal : {false, true}) {
    CAPTURE(terminal);
    auto audio = std::make_shared<runtime::AudioBuffer>();
    std::array<std::int16_t, 512> expected{};
    for (unsigned n = 0; n < expected.size(); ++n)
      expected[n] = std::int16_t(n * 37 - 9000);
    std::latch published(1), retire(1), completed(1);
    bool initialized{}, pushed{};
    std::thread producer([&] {
      {
        runtime::IopHardware hardware;
        initialized = bool(hardware.initialize(audio));
        pushed = audio->push(expected);
        published.count_down();
        retire.wait();
        if (terminal)
          hardware.finish();
        hardware.reset();
      }
      completed.count_down();
    });
    published.wait();
    std::array<std::int16_t, 64> first{};
    const auto before = audio->read_available(first);
    retire.count_down();
    completed.wait();
    std::array<std::int16_t, 512> tail{};
    const auto after = audio->read_available(tail);
    producer.join();
    CHECK(initialized);
    CHECK(pushed);
    CHECK(before == first.size());
    CHECK(std::equal(first.begin(), first.end(), expected.begin()));
    CHECK(after == (terminal ? expected.size() - first.size() : 0));
    if (terminal)
      CHECK(std::equal(tail.begin(), tail.begin() + after,
                       expected.begin() + first.size()));
    CHECK(audio->read_available(tail) == 0);
  }
}

TEST_CASE("EE owned SPU2 control write resumes DMA stalled in stopped mode") {
  auto hw = std::make_unique<runtime::IopHardware>();
  REQUIRE(hw->initialize());
  hw->dma_configuration[4] = 8;
  std::array<std::byte, 16> ram{};
  ram[0] = std::byte{0x56};
  REQUIRE(hw->configure_slice(4, 0, 1, 1, 1));
  REQUIRE(hw->start_dma(4, 0) == 0);
  REQUIRE(hw->advance_dma(1, ram) == 0);
  unsigned chcr{};
  REQUIRE(hw->read(0x1f8010c8, 4, chcr) == 0);
  CHECK((chcr & 0x1000000u) != 0);
  REQUIRE(hw->write(0x1f90019a, 2, 0x20, 1) == 0);
  REQUIRE(hw->advance_dma(2, ram) == 0);
  REQUIRE(hw->read(0x1f8010c8, 4, chcr) == 0);
  CHECK((chcr & 0x1000000u) == 0);
  REQUIRE(hw->write(0x1f9001aa, 2, 0, 2) == 0);
  REQUIRE(hw->write(0x1f90019a, 2, 0x30, 2) == 0);
  unsigned sample{};
  REQUIRE(hw->read(0x1f9001ac, 2, sample, 2) == 0);
  CHECK(sample == 0x56);
}

TEST_CASE(
    "Paused audio preserves queued samples and a partially consumed block") {
  runtime::AudioBuffer audio;
  const std::array<std::int16_t, 8> samples{11, -12, 21, -22, 31, -32, 41, -42};
  REQUIRE(audio.push(samples));
  std::array<std::int16_t, 2> first{};
  audio.read(first);
  CHECK(first == std::array<std::int16_t, 2>{11, -12});
  audio.set_paused(true);
  std::array<std::int16_t, 6> out;
  out.fill(99);
  audio.read(out);
  CHECK(out == std::array<std::int16_t, 6>{});
  CHECK(audio.read_available(out) == 0);
  audio.set_paused(true);
  audio.set_paused(false);
  audio.read(out);
  CHECK(out == std::array<std::int16_t, 6>{21, -22, 31, -32, 41, -42});
}
