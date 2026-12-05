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
// 4 hours. There is no hourly wake-up any more: the device wakes up once per
// 4 h cycle, sends a keep-alive and polls the parent, measures the battery
// and publishes it.
//
// The parent grants far more than that. The device REQUESTS
// ZED_TIMEOUT_8192_MIN (8192 min = 5 d 16 h 32 min, app_node.c) and the
// on-air evidence in notes/2026-12-01-wake-interval-4h-pcap-evidence.md shows
// the request going out and every answer coming back Success with
// mac_data_poll_keepalive=True, i.e. the child entry is extended by the data
// poll itself. 240 min against a granted 8192 min is a 34x margin.
//
// The battery is measured and published on EVERY timer wake-up
// (BATTERY_REPORT_CYCLE_WAKES 1 in app_battery.h), i.e. every 4 hours.
//
// The value is consumed by PWRM_eScheduleActivity() in app_main.c as
// seconds * 1000 * 32 ticks (32 768 Hz): 4 h = 460 800 000 ticks, which fits
// the uint32 argument with room to spare (uint32 tops out at 37.28 h).
#define MAXIMUM_TIME_TO_SLEEP_SEC (4 * 60 * 60)

PUBLIC void APP_vOnWakeTimer1(void);

// Returns TRUE once when the wake-up that has just been handled came from
// the hardware wake-up timer, and clears the flag. FALSE means the device
// was woken up by a button (DIO), which must not be counted as a periodic
// cycle.
PUBLIC bool_t APP_bConsumeTimerWakeUp(void);

#endif /* APP_MAIN_H */
