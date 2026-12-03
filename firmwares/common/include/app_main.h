#ifndef APP_MAIN_H
#define APP_MAIN_H

#ifdef DEBUG_MAIN
#define TRACE_MAIN TRUE
#else
#define TRACE_MAIN FALSE
#endif

#include <jendefs.h>

// Wake-up interval of the timer driven wake-up.
//
// UNCHANGED at 1 hour, deliberately. The hourly wake-up is what keeps the
// device attached to its parent: on every wake-up the firmware sends a
// keep-alive and polls the parent. The timeout the parent actually grants
// is not visible in the firmware (the device only REQUESTS
// ZED_TIMEOUT_8192_MIN), so the hourly cadence must not be stretched on
// speculation.
//
// The battery cadence is handled separately - see BATTERY_REPORT_CYCLE_WAKES
// in app_battery.h: the battery is measured and published on every 4th timer
// wake-up, i.e. every 4 hours, while the device keeps waking up hourly for
// the parent.
//
// The value is consumed by PWRM_eScheduleActivity() in app_main.c as
// seconds * 1000 * 32 ticks (32 768 Hz): 1 h = 115 200 000 ticks.
#define MAXIMUM_TIME_TO_SLEEP_SEC (60 * 60)

PUBLIC void APP_vOnWakeTimer1(void);

// Returns TRUE once when the wake-up that has just been handled came from
// the hardware wake-up timer, and clears the flag. FALSE means the device
// was woken up by a button (DIO), which must not be counted as a periodic
// cycle.
PUBLIC bool_t APP_bConsumeTimerWakeUp(void);

#endif /* APP_MAIN_H */
