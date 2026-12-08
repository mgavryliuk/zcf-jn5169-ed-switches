#include <jendefs.h>

#include "dbg.h"
#include "zcl.h"
#include "zcl_customcommand.h"
#include "AppHardwareApi.h"
#include "PowerConfiguration.h"
#include "zps_apl_zdo.h"

#include "device_config.h"
#include "app_battery.h"
#include "app_node.h"

PRIVATE void vStoreMeasuredBattery(tsZCL_ClusterInstance *psClusterInstance);
PRIVATE teZCL_Status eReportBattery(void);
PRIVATE bool_t bPublishBattery(void);

// The last measured battery voltage (mV) and the percentage that goes with
// it. They are measured in the quiet window of a wake-up - see
// APP_vCaptureBattery() - and published later, so the value that goes on the
// air is the one that was measured while the radio was quiet.
PRIVATE uint16 u16BattLevelmV = 0;
PRIVATE uint8 u8BatteryPercentage = 0;
PRIVATE bool_t bBatteryCaptured = FALSE;

// Number of timer wake-ups since the last PUBLISHED battery value.
//
// The report is due when this reaches BATTERY_REPORT_CYCLE_WAKES (1 wake-up
// = 4 hours with the 4 hour wake-up interval). The counter is reset by every
// successful report, so a button press - which publishes the battery as well
// - restarts the 4 hour cycle.
//
// This is a counter of wake-ups since the last report, NOT the absolute
// wake-up count modulo the cycle length: a modulo counter cannot be reset by
// a button press, which is exactly what the cycle requires.
PRIVATE uint32 u32WakesSinceReport = 0;

// TRUE when a report is owed but the stack did not accept it, e.g. the route
// to the coordinator was not ready yet. The pending report is retried on the
// next wake-up (and on the next button press).
PRIVATE bool_t bReportPending = FALSE;

// The APDU instance of the last report that was handed to the stack with an
// acknowledgement requested. The stack owns it until the confirmation arrives,
// so it is freed there, not at the transmit.
PRIVATE PDUM_thAPduInstance hPendingBatteryApdu = PDUM_INVALID_HANDLE;

// Consecutive reports that were not acknowledged. The MAC acknowledges every
// frame, so a run of missing APS acknowledgements means that the coordinator
// itself no longer takes the frames - the device then rejoins the network, as
// a power cycle would make it do.
#define BATTERY_MAX_REPORT_FAILURES 3
PRIVATE uint8 u8ReportFailures = 0;

/**
 * Measures the battery and keeps the result. Nothing is transmitted.
 *
 * The measurement is taken while the radio is quiet, i.e. in the wake-up
 * callback before the first transmission of the wake-up, because the radio
 * draws its current from the same supply that the ADC measures (VDD1): a
 * measurement taken while the radio transmits reads too low.
 *
 * The value is kept until it is published by APP_vReportRemainingBattery().
 * That is what makes the separation worthwhile: the measurement is taken
 * once, in the quiet window, and it is published whenever a report is due -
 * without a second ADC run, and without the radio being active at the
 * moment of the measurement.
 */
PUBLIC void APP_vCaptureBattery(void)
{
    vAHI_AdcEnable(E_AHI_ADC_SINGLE_SHOT, E_AHI_AP_INPUT_RANGE_2, E_AHI_ADC_SRC_VOLT);
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Getting VDD voltage\n");

    // Three conversions, and the median of them is the published value.
    //
    // The supply monitor is fed through a resistor chain that is only
    // connected while the measurement is made (JN516x datasheet 17.1.2), and
    // the ADC reference is the internal bandgap, which is powered with the
    // analogue domain. Both are switched on by the call above, so the first
    // conversion can be taken before they have settled: it is thrown away.
    //
    // The median of the remaining two is then taken. A single reading can be
    // disturbed by a transient on the supply - the radio domain shares VDD1
    // with the ADC - and a median of three is immune to one outlier, while
    // "throw the first away, keep the second" is not: an outlier in the
    // second reading goes on the air unchanged.
    //
    // The cost is two extra conversions (38 us each at 500 kHz) in a window
    // where the radio is off anyway.
    uint16 u16Adc[3];

    vAHI_AdcStartSample();
    while (bAHI_AdcPoll())
        ;
    (void)u16AHI_AdcRead();          /* the unsettled one */

    vAHI_AdcStartSample();
    while (bAHI_AdcPoll())
        ;
    u16Adc[0] = u16AHI_AdcRead();

    vAHI_AdcStartSample();
    while (bAHI_AdcPoll())
        ;
    u16Adc[1] = u16AHI_AdcRead();

    vAHI_AdcStartSample();
    while (bAHI_AdcPoll())
        ;
    vAHI_AdcDisable();
    u16Adc[2] = u16AHI_AdcRead();

    // The median of three values: the largest of the two smallest ones.
    uint16 u16AdcValue;
    if (((u16Adc[0] <= u16Adc[1]) && (u16Adc[0] >= u16Adc[2])) ||
        ((u16Adc[0] >= u16Adc[1]) && (u16Adc[0] <= u16Adc[2])))
    {
        u16AdcValue = u16Adc[0];
    }
    else if (((u16Adc[1] <= u16Adc[0]) && (u16Adc[1] >= u16Adc[2])) ||
             ((u16Adc[1] >= u16Adc[0]) && (u16Adc[1] <= u16Adc[2])))
    {
        u16AdcValue = u16Adc[1];
    }
    else
    {
        u16AdcValue = u16Adc[2];
    }
    uint32 u32Temp = ((uint32)u16AdcValue * 7410);
    u16BattLevelmV = (u32Temp >> 11);
    if (u16BattLevelmV < BATTERY_MIN_MV)
    {
        u8BatteryPercentage = 0;
        u16BattLevelmV = 0;
    }
    else
    {
        u8BatteryPercentage = (uint8)((u16BattLevelmV - BATTERY_MIN_MV) * 100 / BATTERY_DELTA_MV);
        if (u8BatteryPercentage > 100)
        {
            u8BatteryPercentage = 100;
        }
    }
    bBatteryCaptured = TRUE;
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Voltage: %d mV. MIN: %d, DELTA: %d. Percantage remaining: %d\n",
                u16BattLevelmV, BATTERY_MIN_MV, BATTERY_DELTA_MV, u8BatteryPercentage);
}

/**
 * Writes the measured battery into the shared cluster structure.
 *
 * The report frame is built from that structure, so the value that goes on
 * the air is the value in the structure - the one that was measured in the
 * quiet window.
 */
PRIVATE void vStoreMeasuredBattery(tsZCL_ClusterInstance *psClusterInstance)
{
    ((tsCLD_PowerConfiguration *)psClusterInstance->pvEndPointSharedStructPtr)->u8BatteryVoltage = (uint8)(u16BattLevelmV / 100);
    ((tsCLD_PowerConfiguration *)psClusterInstance->pvEndPointSharedStructPtr)->u8BatteryPercentageRemaining = u8BatteryPercentage * 2;
}

/**
 * Publishes the battery to the coordinator as a standard genPowerCfg report
 * (voltage 0x0020 + percentage 0x0021 in one frame).
 *
 * This is the plain publication: it does NOT touch the 4 hour cycle, so it
 * can be used for the manual report as well. The callers that belong to the
 * periodic cycle use APP_vReportRemainingBattery() below.
 *
 * The value published is the one measured in the quiet window by
 * APP_vCaptureBattery(). Only when nothing was measured yet - e.g. the
 * report that follows a join, where there is no quiet window - the battery
 * is measured here, with the radio active.
 *
 * Returns TRUE when the frame was accepted by the stack.
 */
PRIVATE bool_t bPublishBattery(void)
{
    tsZCL_ClusterInstance *psClusterInstance;
    teZCL_Status eStatus = eZCL_SearchForClusterEntry(sDeviceConfig.u8BasicEndpoint,
                                                       GENERAL_CLUSTER_ID_POWER_CONFIGURATION,
                                                       TRUE,
                                                       &psClusterInstance);
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Search for cluster entry %d in endpoint %d status: %d\n",
                GENERAL_CLUSTER_ID_POWER_CONFIGURATION, sDeviceConfig.u8BasicEndpoint, eStatus);
    if (eStatus != E_ZCL_SUCCESS)
    {
        return FALSE;
    }

    if (!bBatteryCaptured)
    {
        // No quiet measurement yet (the report follows a join, or the wake
        // up callback did not run): measure now, with the radio active.
        APP_vCaptureBattery();
    }

    // The measured value goes into the shared structure, and the frame is
    // built from the structure, so the value on the air is the measured one.
    vStoreMeasuredBattery(psClusterInstance);

    eStatus = eReportBattery();
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Report status: %d\n", eStatus);
    return (eStatus == E_ZCL_SUCCESS);
}

/**
 * Publishes the battery as part of the 4 hour cycle.
 *
 * Both attributes go out in ONE frame (voltage 0x0020 followed by percentage
 * 0x0021), because eZCL_ReportAttribute() sends one attribute per frame and
 * refuses 0x0020 anyway (its static flags carry E_ZCL_AF_RD only).
 *
 * Destination is the coordinator (0x0000) with E_ZCL_AM_SHORT_NO_ACK, the
 * established pattern of this mesh: the coordinator is the only device that
 * turns a ZCL frame into a Zigbee2MQTT 'last_seen' update.
 *
 * A successful report restarts the 4 hour cycle: the cycle is measured from
 * the last published value.
 *
 * Returns TRUE when the frame was accepted by the stack.
 */
PUBLIC bool_t APP_vReportRemainingBattery(void)
{
    if (!bPublishBattery())
    {
        return FALSE;
    }

    // The 4 hour cycle is measured from the last published value, so
    // every successful report restarts it.
    u32WakesSinceReport = 0;
    bReportPending = FALSE;
    return TRUE;
}

/**
 * Called on every TIMER wake-up (the 4 hour periodic wake-up).
 *
 * Publishes the battery, and retries a report that was not accepted by the
 * stack earlier.
 */
PUBLIC void APP_vOnTimerWakeUp(void)
{
    u32WakesSinceReport++;
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Timer wake-up, wakes since last report: %d\n",
                u32WakesSinceReport);

    if ((u32WakesSinceReport >= BATTERY_REPORT_CYCLE_WAKES) || bReportPending)
    {
        if (!APP_vReportRemainingBattery())
        {
            // Keep the report owed: it is retried on the next wake-up, i.e.
            // 4 hours later.
            bReportPending = TRUE;
        }
    }
}

/**
 * Called when the user pressed a button.
 *
 * Publishes the battery and restarts the 4 hour cycle, so the next periodic
 * report is due 4 hours after this press.
 */
PUBLIC void APP_vOnButtonPress(void)
{
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Button press, publishing battery and restarting the cycle\n");

    // The cycle restarts from the press: the counter is reset when the
    // report succeeds (see APP_vReportRemainingBattery). A report that does
    // not make it out stays owed and is retried on the next wake-up.
    if (!APP_vReportRemainingBattery())
    {
        bReportPending = TRUE;
    }

    // If the automatic rejoins failed, the press is the moment to try again.
    APP_vRejoinOnButtonPress();
}

/**
 * Called when the user gave a short press of the side button.
 *
 * This is the manual report: it publishes the battery to the coordinator,
 * which is the only thing that turns into a Zigbee2MQTT 'last_seen' update.
 * The network is not touched - the short press does not reset anything.
 *
 * The 4 hour cycle is NOT restarted: this is a visibility report, not the
 * periodic battery report.
 */
PUBLIC void APP_vOnManualReport(void)
{
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Manual report, publishing battery\n");

    if (bPublishBattery())
    {
        // The value is on the air, but the 4 hour cycle is NOT restarted:
        // this is a visibility report, not the periodic battery report.
        // The periodic report stays due on its own schedule.
        bReportPending = FALSE;
    }
    else
    {
        bReportPending = TRUE;
    }
}

/**
 * Called right after the device joined or rejoined the network.
 *
 * This is the startup report: the device just came up and is on the network,
 * so the coordinator can be reached now.
 */
PUBLIC void APP_vOnNetworkUp(void)
{
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Network up, publishing battery\n");

    if (!APP_vReportRemainingBattery())
    {
        bReportPending = TRUE;
    }
}

/**
 * Builds and sends one Report Attributes frame carrying the battery voltage
 * (0x0020) and the battery percentage (0x0021).
 */
PRIVATE teZCL_Status eReportBattery(void)
{
    tsZCL_ClusterInstance *psClusterInstance;
    teZCL_Status eStatus = eZCL_SearchForClusterEntry(sDeviceConfig.u8BasicEndpoint,
                                                       GENERAL_CLUSTER_ID_POWER_CONFIGURATION,
                                                       TRUE,
                                                       &psClusterInstance);
    if (eStatus != E_ZCL_SUCCESS)
    {
        return eStatus;
    }

    // Both attributes are standard (not manufacturer specific) and are server
    // side attributes, so they are searched with bIsManufacturerSpecific and
    // bIsClientAttribute both FALSE.
    tsZCL_AttributeDefinition *psVoltageDef = NULL;
    tsZCL_AttributeDefinition *psPercentageDef = NULL;
    uint16 u16VoltageIndex = 0;
    uint16 u16PercentageIndex = 0;

    eStatus = eZCL_SearchForAttributeEntry(sDeviceConfig.u8BasicEndpoint,
                                           E_CLD_PWRCFG_ATTR_ID_BATTERY_VOLTAGE,
                                           FALSE,
                                           FALSE,
                                           psClusterInstance,
                                           &psVoltageDef,
                                           &u16VoltageIndex);
    if (eStatus != E_ZCL_SUCCESS)
    {
        DBG_vPrintf(TRACE_BATTERY, "BATTERY: Voltage attribute not found, status: %d\n", eStatus);
        return eStatus;
    }

    eStatus = eZCL_SearchForAttributeEntry(sDeviceConfig.u8BasicEndpoint,
                                           E_CLD_PWRCFG_ATTR_ID_BATTERY_PERCENTAGE_REMAINING,
                                           FALSE,
                                           FALSE,
                                           psClusterInstance,
                                           &psPercentageDef,
                                           &u16PercentageIndex);
    if (eStatus != E_ZCL_SUCCESS)
    {
        DBG_vPrintf(TRACE_BATTERY, "BATTERY: Percentage attribute not found, status: %d\n", eStatus);
        return eStatus;
    }

    PDUM_thAPduInstance hAPdu = hZCL_AllocateAPduInstance();
    if (hAPdu == PDUM_INVALID_HANDLE)
    {
        return E_ZCL_ERR_ZBUFFER_FAIL;
    }

    // A previous report that was never confirmed: the stack gave up on it long
    // ago (the confirmation of a transmitted frame always comes), so the APDU
    // is freed here instead of being leaked. The confirmation of that frame,
    // if it still arrives, finds no pending handle and does nothing.
    if (hPendingBatteryApdu != PDUM_INVALID_HANDLE)
    {
        PDUM_eAPduFreeAPduInstance(hPendingBatteryApdu);
        hPendingBatteryApdu = PDUM_INVALID_HANDLE;
    }

    // Report Attributes is a global command, so the frame type is
    // "acts across entire profile" and the frame is not manufacturer specific.
    uint16 u16Offset = u16ZCL_WriteCommandHeader(hAPdu,
                                                 eFRAME_TYPE_COMMAND_ACTS_ACCROSS_ENTIRE_PROFILE,
                                                 FALSE,
                                                 0,
                                                 TRUE,
                                                 TRUE,
                                                 u8GetTransactionSequenceNumber(),
                                                 E_ZCL_REPORT_ATTRIBUTES);

    // Attribute record: id (little endian) + data type + value.
    u16Offset += PDUM_u16APduInstanceWriteNBO(hAPdu, u16Offset, "h",
                                              E_CLD_PWRCFG_ATTR_ID_BATTERY_VOLTAGE);
    u16Offset += PDUM_u16APduInstanceWriteNBO(hAPdu, u16Offset, "b",
                                              psVoltageDef->eAttributeDataType);
    u16Offset += u16ZCL_WriteAttributeValueIntoBuffer(sDeviceConfig.u8BasicEndpoint,
                                                      E_CLD_PWRCFG_ATTR_ID_BATTERY_VOLTAGE,
                                                      psClusterInstance,
                                                      psVoltageDef,
                                                      u16Offset,
                                                      hAPdu);

    u16Offset += PDUM_u16APduInstanceWriteNBO(hAPdu, u16Offset, "h",
                                              E_CLD_PWRCFG_ATTR_ID_BATTERY_PERCENTAGE_REMAINING);
    u16Offset += PDUM_u16APduInstanceWriteNBO(hAPdu, u16Offset, "b",
                                              psPercentageDef->eAttributeDataType);
    u16Offset += u16ZCL_WriteAttributeValueIntoBuffer(sDeviceConfig.u8BasicEndpoint,
                                                      E_CLD_PWRCFG_ATTR_ID_BATTERY_PERCENTAGE_REMAINING,
                                                      psClusterInstance,
                                                      psPercentageDef,
                                                      u16Offset,
                                                      hAPdu);

    tsZCL_Address addr;
    addr.uAddress.u16DestinationAddress = 0x0000;
    // The report asks for an APS acknowledgement: it is the only sign the
    // device gets that the coordinator took the frame. The result arrives in
    // APP_vBatteryReportConfirmed() (ZPS_EVENT_APS_DATA_CONFIRM).
    addr.eAddressMode = E_ZCL_AM_SHORT;

    eStatus = eZCL_TransmitDataRequest(hAPdu,
                                       u16Offset,
                                       sDeviceConfig.u8BasicEndpoint,
                                       1,
                                       GENERAL_CLUSTER_ID_POWER_CONFIGURATION,
                                       &addr);

    // With an acknowledgement requested the PDU must live until the
    // confirmation arrives: the stack may retransmit it. It is freed in
    // APP_vBatteryReportConfirmed(). On a failure eZCL_TransmitDataRequest()
    // releases the APDU instance itself (zcl_transmit.c frees it before
    // returning E_ZCL_ERR_ZTRANSMIT_FAIL), so freeing it again here would be
    // a double free.
    if (eStatus == E_ZCL_SUCCESS)
    {
        hPendingBatteryApdu = hAPdu;
    }
    return eStatus;
}

// Called from the AF callback with the result of a transmitted battery report.
// Frees the APDU that the stack owned until now and rejoins the network after
// a run of unacknowledged reports.
PUBLIC void APP_vBatteryReportConfirmed(uint8 u8Status, uint16 u16DstAddr, uint8 u8DstEndpoint)
{
    if ((hPendingBatteryApdu == PDUM_INVALID_HANDLE) || (u16DstAddr != 0x0000) || (u8DstEndpoint != 1))
    {
        return;
    }
    PDUM_eAPduFreeAPduInstance(hPendingBatteryApdu);
    hPendingBatteryApdu = PDUM_INVALID_HANDLE;

    if (u8Status == 0)
    {
        u8ReportFailures = 0;
        return;
    }

    u8ReportFailures++;
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Report not acknowledged (%d in a row), status %02x\n",
                u8ReportFailures, u8Status);
    if (u8ReportFailures >= BATTERY_MAX_REPORT_FAILURES)
    {
        u8ReportFailures = 0;
        DBG_vPrintf(TRACE_BATTERY, "BATTERY: Rejoining the network\n");
        // The first attempts are automatic, the next one waits for the main
        // button (see APP_vRequestRejoinAfterReportFailures).
        APP_vRequestRejoinAfterReportFailures();
    }
}
