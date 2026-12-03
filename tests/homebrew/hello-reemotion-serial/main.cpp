#include <cstdint>

namespace {
constexpr std::uintptr_t sio_status_address = 0x1000f130;
constexpr std::uintptr_t sio_tx_address = 0x1000f180;
constexpr std::uint32_t tx_status_mask = 0xf000;
constexpr std::uint32_t tx_fifo_full = 0x8000;
constexpr char message[] = "Hello ReEmotion!\r\n";

void write_serial(char character) {
  const auto *status =
      reinterpret_cast<volatile const std::uint32_t *>(sio_status_address);
  auto *transmit = reinterpret_cast<volatile std::uint8_t *>(sio_tx_address);

  // Use the same transmit-ready condition as PS2SDK's EE sio_putc.
  while ((*status & tx_status_mask) == tx_fifo_full) {
  }
  *transmit = static_cast<std::uint8_t>(character);
}
} // namespace

extern "C" int serial_main() {
  for (const char *character = message; *character != '\0'; ++character) {
    write_serial(*character);
  }
  return 0;
}
