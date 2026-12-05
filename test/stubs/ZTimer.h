#ifndef ZTIMER_STUB_H
#define ZTIMER_STUB_H
#include <jendefs.h>
#define ZTIMER_TIME_MSEC(x) (x)
typedef enum { E_ZTIMER_STATE_CLOSED, E_ZTIMER_STATE_STOPPED, E_ZTIMER_STATE_RUNNING } ZTIMER_teState;
typedef enum { E_ZTIMER_OK, E_ZTIMER_FAIL } ZTIMER_teStatus;
#define ZTIMER_FLAG_PREVENT_SLEEP 0x01
extern uint8 g_u8TimerState[8];
ZTIMER_teStatus ZTIMER_eStart(uint8 u8TimerIndex, uint32 u32Time);
ZTIMER_teStatus ZTIMER_eStop(uint8 u8TimerIndex);
ZTIMER_teState ZTIMER_eGetState(uint8 u8TimerIndex);
#endif
