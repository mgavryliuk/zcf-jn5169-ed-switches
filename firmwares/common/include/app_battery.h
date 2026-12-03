
#ifndef APP_BATTERY_H
#define APP_BATTERY_H

#ifdef DEBUG_BATTERY
#define TRACE_BATTERY TRUE
#else
#define TRACE_BATTERY FALSE
#endif

#define BATTERY_MIN_MV (2000)
#define BATTERY_MAX_MV (3000)
#define BATTERY_DELTA_MV (BATTERY_MAX_MV - BATTERY_MIN_MV)

// The battery is measured and published on every 4th timer wake-up, i.e.
// every 4 hours, while the device itself keeps waking up every hour for the
// parent (see MAXIMUM_TIME_TO_SLEEP_SEC in app_main.h).
//
// The upstream firmware measured the battery only every 51st call
// (BATTERY_MEASURE_DELAY_CYCLES 50), i.e. roughly every 51 hours, and only
// published it when the value had changed - which for a CR2032 happens
// rarely. Hence the long gap between battery updates in Zigbee2MQTT.
#define BATTERY_REPORT_CYCLE_WAKES (4)

#include <jendefs.h>

// Measures the battery and publishes it to the coordinator as a standard
// genPowerCfg report (voltage 0x0020 + percentage 0x0021 in one frame).
// The measurement is done INSIDE this function, so there is no separate
// "measure only" path: a measurement whose result is not sent is useless.
//
// The 4 hour cycle restarts from every successful report, so a button press
// (which publishes the battery as well) postpones the next periodic report.
//
// Returns TRUE when the frame was handed over to the stack, FALSE otherwise.
PUBLIC bool_t APP_vReportRemainingBattery(void);

// Called on every TIMER wake-up (the 1 hour periodic wake-up).
// Publishes the battery when the 4 hour cycle is due, and retries a report
// that could not be sent earlier.
PUBLIC void APP_vOnTimerWakeUp(void);

// Called when the user pressed a button.
// Publishes the battery and restarts the 4 hour cycle.
PUBLIC void APP_vOnButtonPress(void);

// Called right after the device joined or rejoined the network.
// Publishes the battery, i.e. the startup report.
PUBLIC void APP_vOnNetworkUp(void);

#endif /* APP_BATTERY_H */
