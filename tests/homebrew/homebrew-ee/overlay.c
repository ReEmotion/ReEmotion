#include <stdint.h>

extern void serial_puts(const char *);
extern void scalar_hex32(const uint32_t *);
extern const uint32_t overlay_source_v1[], overlay_source_v2[],
    overlay_source_v3[];

static __attribute__((noinline)) uint32_t
replace_and_call(const uint32_t *source, uint32_t address) {
  volatile uint32_t *destination = (volatile uint32_t *)address;
  for (uint32_t i = 0; i < 3; ++i)
    destination[i] = source[i];
  __asm__ volatile("sync.l" ::: "memory");
  return ((uint32_t (*)(void))address)();
}
static __attribute__((noinline)) int report(const char *name, uint32_t actual,
                                            uint32_t expected) {
  serial_puts(name);
  serial_puts(" actual=");
  scalar_hex32(&actual);
  serial_puts(" expected=");
  scalar_hex32(&expected);
  serial_puts(actual == expected ? " PASS\r\n" : " FAIL\r\n");
  return actual != expected;
}
/* This separate entry belongs to the grouped EE ELF. The runner selects it
 * explicitly; the ordinary MMI/VIF entry and its literal reports stay intact.
 * v3 has no native candidate, so auto must use current bytes and can return to
 * the compiled continuation before the final v1 installation. */
int overlay_suite(void) {
  int errors = 0;
  errors +=
      report("Overlay.v1", replace_and_call(overlay_source_v1, 0x80000), 21);
  errors +=
      report("Overlay.v2", replace_and_call(overlay_source_v2, 0x80000), 42);
  errors += report("Overlay.fallback",
                   replace_and_call(overlay_source_v3, 0x80000), 63);
  errors += report("Overlay.relocated",
                   replace_and_call(overlay_source_v3, 0x90000), 63);
  errors += report("Overlay.restore",
                   replace_and_call(overlay_source_v1, 0x80000), 21);
  serial_puts(errors ? "EE overlay suite FAIL\r\n"
                     : "EE overlay suite PASS\r\n");
  return errors;
}
