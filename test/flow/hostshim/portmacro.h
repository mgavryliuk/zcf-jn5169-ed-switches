/* Host port of the SDK's portmacro header (app_main.c only).
 * The JN516x variant is ARM inline assembly; on the host every macro
 * becomes the equivalent no-op.
 */
#ifndef HOST_PORTMACRO_H
#define HOST_PORTMACRO_H

#define SR_SM       (0x00000001UL)
#define SR_TEE      (0x00000002UL)
#define SR_IEE      (0x00000004UL)
#define SR_EPH      (0x00004000UL)

#define CLEAR_SR_BITS(bits)   do { } while (0)
#define SET_SR_BITS(bits)     do { } while (0)
#define SET_IPL(ipl)          do { (void)(ipl); } while (0)
#define GET_IPL(ipl)          do { (ipl) = 0; } while (0)
#define GET_IHPR(ihpr)        do { (ihpr) = 0; } while (0)
#define SET_PIC_MR(mask)      do { (void)(mask); } while (0)
#define portENABLE_INTERRUPTS()   do { } while (0)
#define portDISABLE_INTERRUPTS()  do { } while (0)
#define CLEAR_TTMR_IP()          do { } while (0)
#define TICK_TIMER_IP_BIT_MASK   0x10000000UL
#define portBYTE_ALIGNMENT        4
#define portNOP()                 do { } while (0)
#define TARGET_INITIALISE()       do { } while (0)

#endif
