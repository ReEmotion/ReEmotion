// Manual reference adapter: links the original pinned Play! library, never the
// extracted ReEmotion library. Only our controlled REAUD001 traces are
// accepted.
#include "../tests/support/audio_wave.hpp"
#include "iop/Iop_Spu2.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>

int main(int argc, char **argv) {
  if (argc != 4)
    return 2;
  std::ifstream trace(argv[1], std::ios::binary);
  std::array<char, 8> magic{};
  trace.read(magic.data(), magic.size());
  if (!trace || std::memcmp(magic.data(), "REAUD001", 8))
    return 3;
  auto ram = std::make_unique<uint8[]>(2 * 1024 * 1024);
  Iop::CSpuSampleCache cache;
  Iop::CSpuIrqWatcher irq;
  Iop::CSpuBase core0(ram.get(), 2 * 1024 * 1024, &cache, &irq, 0);
  Iop::CSpuBase core1(ram.get(), 2 * 1024 * 1024, &cache, &irq, 1);
  Iop::CSpu2 regs(core0, core1);
  core0.SetDestinationSamplingRate(48000);
  core1.SetDestinationSamplingRate(48000);
  regs.GetCore(0)->SetBaseSamplingRate(48000);
  regs.GetCore(1)->SetBaseSamplingRate(48000);
  reemotion::test::AudioWave output(argv[2]);
  std::ofstream observations(argv[3]);
  auto integer = [&](std::uint32_t &value) {
    std::array<unsigned char, 4> bytes{};
    trace.read(reinterpret_cast<char *>(bytes.data()), 4);
    value = bytes[0] | (std::uint32_t(bytes[1]) << 8) |
            (std::uint32_t(bytes[2]) << 16) | (std::uint32_t(bytes[3]) << 24);
    return bool(trace);
  };
  for (unsigned event = 0; event < 1000000; ++event) {
    if (trace.peek() == std::char_traits<char>::eof())
      return trace.eof() && output.finish() && observations.good() ? 0 : 4;
    std::uint32_t kind{}, address{}, value{}, size{};
    if (!integer(kind) || !integer(address) || !integer(value) ||
        !integer(size))
      return 5;
    if (kind == 1) {
      if (address < 0x1f900000 || address > 0x1f9007fe || address % 2 || size)
        return 6;
      regs.WriteRegister(address, value);
    } else if (kind == 2) {
      if (address > 1 || size > 4096 || !size || size % 4 || value != 1)
        return 7;
      std::array<uint8, 4096> bytes{};
      trace.read(reinterpret_cast<char *>(bytes.data()), size);
      if (!trace)
        return 8;
      auto &core = address ? core1 : core0;
      const auto consumed = core.ReceiveDma(bytes.data(), 4, size / 4, 0) * 4;
      observations << "dma " << consumed << '\n';
    } else if (kind == 3) {
      if (address || value || !size || size > 256)
        return 9;
      std::array<int16, 512> samples{}, other{};
      core0.Render(samples.data(), size * 2);
      if (core1.IsEnabled()) {
        core1.Render(other.data(), size * 2);
        for (unsigned i = 0; i < size * 2; ++i) {
          Iop::CSpuBase::MixSamples(
              samples[i], i % 2 ? core1.m_extInputVolR : core1.m_extInputVolL,
              &other[i]);
          samples[i] = other[i];
        }
      }
      if (output.frames() > 48000 * 60 ||
          !output.append(std::span(samples).first(size * 2)))
        return 10;
    } else if (kind == 4) {
      if (address < 0x1f900000 || address > 0x1f9007fe || address % 2 || size)
        return 11;
      observations << "read " << std::hex << address << ' '
                   << regs.ReadRegister(address) << std::dec << '\n';
    } else {
      return 12;
    }
  }
  return 13;
}
