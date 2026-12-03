/* Compile the package implementations under private test names. Never replace
 * libc in the host test executable or execute translated guest code here. */
#define memcpy reemotion_test_memcpy
#define memmove reemotion_test_memmove
#define memset reemotion_test_memset
#include "../../src/aot/stub/package_memory.c"
