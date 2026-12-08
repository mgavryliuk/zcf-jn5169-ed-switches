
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

// The battery is measured and published on every timer wake-up, i.e. every
// 4 hours - the device itself wakes up every 4 hours (see
// MAXIMUM_TIME_TO_SLEEP_SEC in app_main.h), there is no hourly wake-up.
//
// The upstream firmware measured the battery only every 51st call
// (BATTERY_MEASURE_DELAY_CYCLES 50), i.e. roughly every 51 hours, and only
// published it when the value had changed - which for a CR2032 happens
// rarely. Hence the long gap between battery updates in Zigbee2MQTT.
#define BATTERY_REPORT_CYCLE_WAKES (1)

#include <jendefs.h>

// Measures the battery voltage and keeps the result. Nothing is transmitted
// here.
//
// The measurement is taken while the radio is quiet - in the wake-up
// callback, before the first transmission of the wake-up - because the radio
// draws its current from the same supply that the ADC measures (VDD1), so a
// measurement taken during a transmission reads too low.
//
// The value is published later by APP_vReportRemainingBattery(), which is
// what makes it worth measuring it separately.
PUBLIC void APP_vCaptureBattery(void);

// Publishes the measured battery to the coordinator as a standard genPowerCfg
// report (voltage 0x0020 + percentage 0x0021 in one frame).
//
// The value that goes on the air is the one measured by the last
// APP_vCaptureBattery() call, i.e. the one taken in the quiet window before
// the first transmission of this wake-up. When no measurement was taken yet
// (e.g. the report that follows a join), one is taken now - with the radio
// active, so the value is lower.
//
// The 4 hour cycle restarts from every successful report, so a button press
// (which publishes the battery as well) postpones the next periodic report.
//
// Returns TRUE when the frame was handed over to the stack, FALSE otherwise.
PUBLIC bool_t APP_vReportRemainingBattery(void);

// Called on every TIMER wake-up (the 4 hour periodic wake-up).
// Publishes the battery, and retries a report that could not be sent earlier.
PUBLIC void APP_vOnTimerWakeUp(void);

// Called when the user pressed a button.
// Publishes the battery and restarts the 4 hour cycle.
PUBLIC void APP_vOnButtonPress(void);

// Called when the user gave a short press of the side button.
// Publishes the battery, which is the manual report that makes the device
// visible in Zigbee2MQTT again. The network is NOT touched.
PUBLIC void APP_vOnManualReport(void);

// Called right after the device joined or rejoined the network.
// Publishes the battery, i.e. the startup report.
PUBLIC void APP_vOnNetworkUp(void);

// Called from the AF callback when the transmission of a battery report was
// confirmed. The APDU is freed here and the network is rejoined after a run of
// unacknowledged reports.
PUBLIC void APP_vBatteryReportConfirmed(uint8 u8Status, uint16 u16DstAddr, uint8 u8DstEndpoint);

#endif /* APP_BATTERY_H */
