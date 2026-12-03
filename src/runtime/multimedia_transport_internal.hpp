#pragma once
#include "multimedia_transport.hpp"
#include "reemotion/runtime/abi_constants.h"
#include "reemotion/support/profiling.hpp"
#include "reemotion/support/spsc_ring_buffer.hpp"
#include "spu2.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <new>
#include <optional>
#include <pthread.h>
#include <utility>

namespace reemotion::runtime::detail {
// Retained only for independent sound fixtures. Product EE/IPU/SPU2 execution
// never creates this object or its queues/thread.
struct MultimediaTransport::Impl {
  enum class Kind : std::uint32_t { read, write, dma, reset, render };
  struct Message {
    Kind kind{};
    std::uint32_t address{}, width{}, value{}, size{}, status{}, consumed{},
        irq{};
    std::uint64_t sequence{};
    std::array<std::byte, 4096> bytes{};
  };
  support::SpscRingBuffer<Message, 8> commands, replies;
  std::unique_ptr<Spu2> sound;
  profiling::RuntimeCounters profile;
  std::shared_ptr<AudioBuffer> audio;
  std::array<std::int16_t, 512> pcm_pending{};
  unsigned pcm_at{};
  std::uint32_t owner_irq{};
  pthread_t thread{};
  std::optional<pthread_t> owner;
  bool started{};
  std::atomic<bool> stopped{};
  struct Wake {
    enum class Reason { none, data, space };
    std::mutex mutex;
    std::condition_variable condition;
    std::atomic<std::uint64_t> notification{};
    std::atomic<unsigned> waiters{};
    std::atomic<Reason> reason{Reason::none};
    std::uint64_t ticket() const noexcept {
      return notification.load(std::memory_order_seq_cst);
    }
    void signal(bool space = false) noexcept {
      notification.fetch_add(1, std::memory_order_seq_cst);
      if (waiters.load(std::memory_order_seq_cst) &&
          (!space || reason.load(std::memory_order_seq_cst) == Reason::space)) {
        std::lock_guard lock(mutex);
        condition.notify_one();
      }
    }
    void wait(std::uint64_t seen, const std::atomic<bool> &stopped,
              Reason why = Reason::data) {
      std::unique_lock lock(mutex);
      reason.store(why, std::memory_order_seq_cst);
      waiters.fetch_add(1, std::memory_order_seq_cst);
      condition.wait(lock, [&] { return ticket() != seen || stopped.load(); });
      waiters.fetch_sub(1, std::memory_order_seq_cst);
      reason.store(Reason::none, std::memory_order_seq_cst);
    }
  } owner_wake, worker_wake;
  std::uint64_t sequence{};
  std::uint32_t request(Message &message) {
    const auto caller = ::pthread_self();
    if (owner && !::pthread_equal(*owner, caller))
      return 4;
    owner = caller;
    if (stopped.load() || sequence == UINT64_MAX)
      return 4;
    message.sequence = ++sequence;
    while (!commands.try_push(message)) {
      const auto seen = owner_wake.ticket();
      if (stopped.load())
        return 4;
      if (commands.try_push(message))
        break;
      owner_wake.wait(seen, stopped, Wake::Reason::space);
    }
    worker_wake.signal();
    for (;;) {
      const auto seen = owner_wake.ticket();
      Message reply;
      if (replies.try_pop(reply)) {
        worker_wake.signal(true);
        if (reply.sequence != message.sequence)
          return 4;
        owner_irq = reply.irq;
        message = reply;
        return reply.status;
      }
      if (stopped.load())
        return 4;
      owner_wake.wait(seen, stopped);
    }
  }
  void run() {
    (void)::pthread_setname_np(::pthread_self(), "reemotion-media");
    for (;;) {
      const auto seen = worker_wake.ticket();
      if (stopped.load())
        return;
      Message message;
      if (!commands.try_pop(message)) {
        worker_wake.wait(seen, stopped);
        continue;
      }
      owner_wake.signal(true);
      switch (message.kind) {
      case Kind::read:
        message.status =
            sound ? sound->read(message.address, message.width, message.value)
                  : 4;
        break;
      case Kind::write:
        message.status =
            sound ? sound->write(message.address, message.width, message.value)
                  : 4;
        break;
      case Kind::dma:
        message.status =
            sound ? sound->dma(message.address, message.value,
                               std::span(message.bytes).first(message.size),
                               message.consumed)
                  : 4;
        break;
      case Kind::render: {
        profile.add(profiling::RuntimeMetric::audio_render_calls);
        profile.add(profiling::RuntimeMetric::audio_generated_frames,
                    message.size);
        std::array<std::int16_t, 512> pcm{};
        if (!sound) {
          message.status = 4;
          break;
        }
        sound->render(std::span(pcm).first(message.size * 2));
        message.value = sound->irq_mask();
        for (unsigned at = 0; at < message.size * 2; ++at) {
          pcm_pending[pcm_at++] = pcm[at];
          if (pcm_at == pcm_pending.size()) {
            if (audio) {
              if (audio->push(pcm_pending))
                profile.add(profiling::RuntimeMetric::audio_output_blocks);
              else
                profile.add(profiling::RuntimeMetric::audio_dropped_blocks);
            }
            pcm_at = 0;
          }
        }
        break;
      }
      case Kind::reset:
        pcm_at = 0;
        if (audio)
          audio->reset();
        if (sound)
          sound->reset();
        break;
      }
      message.irq = sound->irq_mask();
      while (!stopped.load()) {
        const auto ticket = worker_wake.ticket();
        if (replies.try_push(message)) {
          owner_wake.signal();
          break;
        }
        worker_wake.wait(ticket, stopped, Wake::Reason::space);
      }
    }
  }
};
} // namespace reemotion::runtime::detail
