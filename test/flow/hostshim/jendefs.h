/*
 * Host port of the SDK's jendefs.h.
 *
 * The SDK defines INLINE as "extern inline" for compilers older than GCC 5.
 * Clang reports __GNUC__ == 4, so on the host every "inline" wrapper would
 * emit its body into every translation unit, and the linker would then see
 * the same symbol defined dozens of times.
 *
 * The ARM firmware is built with a newer GCC, where INLINE is a plain
 * "inline". Here the wrappers are made "static inline" instead: every
 * translation unit gets its own private copy, exactly like the inlined
 * behaviour of the firmware, and the linker sees a single definition.
 */
#ifndef HOST_JENDEFS_H
#define HOST_JENDEFS_H

#include_next <jendefs.h>

#undef INLINE
#define INLINE static inline

#endif /* HOST_JENDEFS_H */
