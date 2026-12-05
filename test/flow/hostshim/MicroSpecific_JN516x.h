/* Host port of the SDK's MicroSpecific header.
 *
 * The JN516x variant pulls in MicroSpecific_ba.h, whose interrupt-control
 * macros contain ARM inline assembly. The host build only needs the queue
 * to compile, so the macros are replaced by their no-op equivalents and
 * the rest of the header is not needed.
 */
#ifndef HOST_MICROSPECIFIC_JN516X_H
#define HOST_MICROSPECIFIC_JN516X_H

#define MICRO_SPECIFIC_INCLUDED

#define MICRO_DISABLE_AND_SAVE_INTERRUPTS(u32Store)   do { (u32Store) = 0; } while (0)
#define MICRO_RESTORE_INTERRUPTS(u32Store)            do { (void)(u32Store); } while (0)
#define MICRO_ENABLE_INTERRUPTS()                    do { } while (0)
#define MICRO_DISABLE_INTERRUPTS()                   do { } while (0)
#define MICRO_ENABLE_TICK_TIMER_INTERRUPT()          do { } while (0)
#define MICRO_INT_STORAGE                            uint32 u32InterruptStore
#define MICRO_INT_ENABLE_ONLY(A)                     MICRO_DISABLE_AND_SAVE_INTERRUPTS(u32InterruptStore)
#define MICRO_INT_RESTORE_STATE()                    MICRO_RESTORE_INTERRUPTS(u32InterruptStore)

#endif
