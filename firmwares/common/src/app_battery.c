#include <jendefs.h>

#include "dbg.h"
#include "zcl.h"
#include "zcl_customcommand.h"
#include "AppHardwareApi.h"
#include "PowerConfiguration.h"

#include "device_config.h"
#include "app_battery.h"

PRIVATE void vMeasureBattery(void);
PRIVATE teZCL_Status eReportBattery(void);

// Number of timer wake-ups since the last PUBLISHED battery value.
//
// The report is due when this reaches BATTERY_REPORT_CYCLE_WAKES (4 wake-ups
// = 4 hours with the 1 hour wake-up interval). The counter is reset by every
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

/**
 * Measures the battery and publishes it to the coordinator.
 *
 * The measurement is taken HERE, not by the caller, and the fresh value is
 * written into the shared cluster structure before the PDU is built. That
 * ordering is what makes "measure before transmit" true: the value that goes
 * on the air is the value in the structure, and the structure was written by
 * the measurement that has just run.
 *
 * There is deliberately no "measure only" entry point: a measurement whose
 * result is never transmitted is wasted work, and in the reference firmware
 * it was exactly that - the ADC was sampled on every wake-up but the value
 * only reached Zigbee2MQTT ~51 hours later, when the ZCL report scheduler
 * happened to notice that the attribute had changed.
 *
 * Both attributes go out in ONE frame (voltage 0x0020 followed by percentage
 * 0x0021), because eZCL_ReportAttribute() sends one attribute per frame and
 * refuses 0x0020 anyway (its static flags carry E_ZCL_AF_RD only).
 *
 * Destination is the coordinator (0x0000) with E_ZCL_AM_SHORT_NO_ACK, the
 * established pattern of this mesh: the coordinator is the only device that
 * turns a ZCL frame into a Zigbee2MQTT 'last_seen' update.
 *
 * Returns TRUE when the frame was accepted by the stack.
 */
PUBLIC bool_t APP_vReportRemainingBattery(void)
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

    // Fresh sample first, into the shared structure.
    vMeasureBattery();

    eStatus = eReportBattery();
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Report status: %d\n", eStatus);
    if (eStatus == E_ZCL_SUCCESS)
    {
        // The 4 hour cycle is measured from the last published value, so
        // every successful report restarts it.
        u32WakesSinceReport = 0;
        bReportPending = FALSE;
        return TRUE;
    }
    return FALSE;
}

/**
 * Called on every TIMER wake-up (the 1 hour periodic wake-up).
 *
 * Publishes the battery when the 4 hour cycle is due, and retries a report
 * that was not accepted by the stack earlier.
 */
PUBLIC void APP_vOnTimerWakeUp(void)
{
    u32WakesSinceReport++;
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Timer wake-up %d, wakes since last report: %d\n",
                u32WakesSinceReport, u32WakesSinceReport);

    if ((u32WakesSinceReport >= BATTERY_REPORT_CYCLE_WAKES) || bReportPending)
    {
        if (!APP_vReportRemainingBattery())
        {
            // Keep the report owed: it is retried on the next wake-up.
            bReportPending = TRUE;
        }
    }
}

/**
 * Called when the user pressed a button.
 *
 * Publishes the battery and restarts the 4 hour cycle, so the next periodic
 * report is due 4 wake-ups after this press.
 */
PUBLIC void APP_vOnButtonPress(void)
{
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Button press, publishing battery and restarting the cycle\n");

    // The cycle restarts from the press: the counter is reset when the
    // report succeeds (see APP_vReportRemainingBattery). A report that
    // does not make it out stays owed and is retried on the next wake-up.
    if (!APP_vReportRemainingBattery())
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
    addr.eAddressMode = E_ZCL_AM_SHORT_NO_ACK;

    eStatus = eZCL_TransmitDataRequest(hAPdu,
                                       u16Offset,
                                       sDeviceConfig.u8BasicEndpoint,
                                       1,
                                       GENERAL_CLUSTER_ID_POWER_CONFIGURATION,
                                       &addr);

    // The PDU is freed only when the frame was accepted by the stack.
    // On a failure eZCL_TransmitDataRequest() releases the APDU instance
    // itself (zcl_transmit.c frees it before returning
    // E_ZCL_ERR_ZTRANSMIT_FAIL), so freeing it again here would be a double
    // free.
    if (eStatus == E_ZCL_SUCCESS)
    {
        PDUM_eAPduFreeAPduInstance(hAPdu);
    }
    return eStatus;
}

PRIVATE void vMeasureBattery(void) {
    uint8 u8BatteryPercentageRemaining;

    vAHI_AdcEnable(E_AHI_ADC_SINGLE_SHOT, E_AHI_AP_INPUT_RANGE_2, E_AHI_ADC_SRC_VOLT);
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Getting VDD voltage\n");
    vAHI_AdcStartSample();
    while (bAHI_AdcPoll())
        ;
    vAHI_AdcDisable();
    uint16 u16AdcValue = u16AHI_AdcRead();
    uint32 u32Temp = ((uint32)u16AdcValue * 7410);
    uint16 u16BattLevelmV = (u32Temp >> 11);
    if (u16BattLevelmV < BATTERY_MIN_MV)
    {
        u8BatteryPercentageRemaining = 0;
        u16BattLevelmV = 0;
    }
    else
    {
        u8BatteryPercentageRemaining = (uint8)((u16BattLevelmV - BATTERY_MIN_MV) * 100 / BATTERY_DELTA_MV);
        if (u8BatteryPercentageRemaining > 100)
        {
            u8BatteryPercentageRemaining = 100;
        }
    }
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Voltage: %d mV. MIN: %d, DELTA: %d. Percantage remaining: %d\n",
                u16BattLevelmV, BATTERY_MIN_MV, BATTERY_DELTA_MV, u8BatteryPercentageRemaining);

    tsZCL_ClusterInstance *psZCL_ClusterInstance;
    teZCL_Status eStatus = eZCL_SearchForClusterEntry(sDeviceConfig.u8BasicEndpoint, GENERAL_CLUSTER_ID_POWER_CONFIGURATION, TRUE, &psZCL_ClusterInstance);
    DBG_vPrintf(TRACE_BATTERY, "BATTERY: Search for cluster entry %d in endpoint %d status: %d\n", GENERAL_CLUSTER_ID_POWER_CONFIGURATION, sDeviceConfig.u8BasicEndpoint, eStatus);

    ((tsCLD_PowerConfiguration *)psZCL_ClusterInstance->pvEndPointSharedStructPtr)->u8BatteryVoltage = (uint8)(u16BattLevelmV / 100);
    ((tsCLD_PowerConfiguration *)psZCL_ClusterInstance->pvEndPointSharedStructPtr)->u8BatteryPercentageRemaining = u8BatteryPercentageRemaining * 2;
}
