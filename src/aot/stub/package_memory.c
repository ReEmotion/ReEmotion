#include <stddef.h>
#include <stdint.h>
/* Keep these freestanding loops intact: converting them back to a libc call
 * would recurse. They execute at entry/exit, outside the normal MMIO loop. */
#define SUPPORT __attribute__((visibility("hidden"), noinline, optnone))
SUPPORT void *memcpy(void *destination, const void *source, size_t count) {
  unsigned char *d = destination;
  const unsigned char *s = source;
  for (size_t i = 0; i < count; ++i)
    d[i] = s[i];
  return destination;
}
SUPPORT void *memset(void *destination, int value, size_t count) {
  unsigned char *d = destination;
  for (size_t i = 0; i < count; ++i)
    d[i] = (unsigned char)value;
  return destination;
}
SUPPORT void *memmove(void *destination, const void *source, size_t count) {
  /* Choose copy direction without subtracting unrelated C pointers. Backward
   * copying preserves overlap when the destination follows the source; none
   * of these package-local routines consults guest mappings or MMIO. */
  unsigned char *d = destination;
  const unsigned char *s = source;
  if ((uintptr_t)d <= (uintptr_t)s) {
    for (size_t i = 0; i < count; ++i)
      d[i] = s[i];
  } else {
    while (count) {
      --count;
      d[count] = s[count];
    }
  }
  return destination;
}
