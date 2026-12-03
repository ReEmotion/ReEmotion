#include <stdint.h>
extern void serial_puts(const char *);
extern void scalar_hex32(const uint32_t *);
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
#define ARITH(name, instruction, a, b, expected_lo, expected_hi)               \
  do {                                                                         \
    uint64_t x = (a), y = (b), result;                                         \
    __asm__ volatile(instruction " %0,%1,%2" : "=r"(result) : "r"(x), "r"(y)); \
    errors += report(name ".lo", (uint32_t)result, expected_lo);               \
    errors += report(name ".hi", (uint32_t)(result >> 32), expected_hi);       \
  } while (0)
#define TRAP(name, instruction, a, b)                                          \
  do {                                                                         \
    uint64_t x = (a), y = (b);                                                 \
    __asm__ volatile(instruction " %0,%1" ::"r"(x), "r"(y) : "memory");        \
    errors += report(name, 1, 1);                                              \
  } while (0)
#define TRAPI(name, instruction, a)                                            \
  do {                                                                         \
    uint64_t x = (a);                                                          \
    __asm__ volatile(instruction " %0,-1" ::"r"(x) : "memory");                \
    errors += report(name, 1, 1);                                              \
  } while (0)
#define DECLARE(name) extern void probe_##name(uint32_t *, uint64_t)
DECLARE(BLTZAL);
DECLARE(BLTZL);
DECLARE(BGEZL);
DECLARE(BLTZALL);
DECLARE(BGEZALL);
DECLARE(BLEZL);
DECLARE(BGTZL);
DECLARE(BC0FL);
DECLARE(BC0TL);
int scalar_suite(void) {
  int errors = 0;
  ARITH("ADD", "add", 0xffffffff, 1, 0, 0);
  ARITH("SUB", "sub", 0x80000001, 1, 0x80000000, 0xffffffff);
  ARITH("DADD", "dadd", 0xffffffff, 1, 0, 1);
  uint64_t result, x = 0;
  __asm__ volatile("daddi %0,%1,-1" : "=r"(result) : "r"(x));
  errors += report("DADDI.lo", (uint32_t)result, 0xffffffff);
  errors += report("DADDI.hi", (uint32_t)(result >> 32), 0xffffffff);
  ARITH("DSUB", "dsub", UINT64_C(0x100000000), 1, 0xffffffff, 0);
  TRAP("TGE", "tge", UINT64_MAX, 0);
  TRAP("TGEU", "tgeu", 0, UINT64_MAX);
  TRAP("TLT", "tlt", 0, UINT64_MAX);
  TRAP("TLTU", "tltu", UINT64_MAX, 0);
  TRAP("TNE", "tne", 2, 2);
  TRAPI("TGEI", "tgei", UINT64_MAX - 1);
  TRAPI("TGEIU", "tgeiu", 0);
  TRAPI("TLTI", "tlti", 0);
  TRAPI("TLTIU", "tltiu", UINT64_MAX);
  TRAPI("TEQI", "teqi", 0);
  TRAPI("TNEI", "tnei", UINT64_MAX);
#define BRANCH(name, neg, likely)                                              \
  do {                                                                         \
    uint32_t actual[3];                                                        \
    probe_##name(actual, UINT64_MAX);                                          \
    errors += report(#name ".negative.target", actual[0], neg);                \
    errors +=                                                                  \
        report(#name ".negative.slot", actual[1], (neg) || (likely) == 0);     \
    errors += report(#name ".negative.link", actual[2], 0);                    \
    probe_##name(actual, 1);                                                   \
    errors += report(#name ".positive.target", actual[0], !(neg));             \
    errors +=                                                                  \
        report(#name ".positive.slot", actual[1], !(neg) || (likely) == 0);    \
    errors += report(#name ".positive.link", actual[2], 0);                    \
  } while (0)
  BRANCH(BLTZAL, 1, 0);
  BRANCH(BLTZL, 1, 1);
  BRANCH(BGEZL, 0, 1);
  BRANCH(BLTZALL, 1, 1);
  BRANCH(BGEZALL, 0, 1);
  BRANCH(BLEZL, 1, 1);
  BRANCH(BGTZL, 0, 1);
  /* No channels are selected in the startup PCR, so BC0 is true. */
  uint32_t actual[3];
  probe_BC0FL(actual, 0);
  errors += report("BC0FL.target", actual[0], 0);
  errors += report("BC0FL.slot", actual[1], 0);
  probe_BC0TL(actual, 0);
  errors += report("BC0TL.target", actual[0], 1);
  errors += report("BC0TL.slot", actual[1], 1);
  serial_puts(errors ? "EE scalar suite FAIL\r\n" : "EE scalar suite PASS\r\n");
  return errors;
}
