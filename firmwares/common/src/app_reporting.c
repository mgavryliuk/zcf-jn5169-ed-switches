#include "dbg.h"
#include "zcl.h"
#include "PowerConfiguration.h"

#include "zcl_options.h"
#include "app_reporting.h"

// The battery attributes are NOT registered with the ZCL report scheduler.
//
// The scheduler would publish them by itself: it wakes on the ZCL tick, sees
// that the attribute value in the shared cluster structure differs from the
// value it stored last time, and sends a report to the bound address (the
// coordinator, via BOUND_REPORT_ADDR_MODE). That is exactly the mechanism
// that produced the ~50 h gap in Zigbee2MQTT upstream, because the value only
// changed when the battery measurement ran.
//
// The app sends the battery itself (APP_vReportRemainingBattery), so the
// scheduler is switched off for these two attributes:
//   u16MinimumReportingInterval = REPORTING_MINIMUM_NOT_SET (0xffff)
//   u16MaximumReportingInterval = REPORTING_MAXIMUM_TURNED_OFF (0xffff)
// With the maximum interval set to REPORTING_MAXIMUM_TURNED_OFF both
// bPeriodicTimerFired() and bReportableDifferenceTimerFired() in
// zcl_reportScheduler.c return FALSE, so bHasTimerFired() is FALSE and the
// scheduler never puts a battery frame on the air. Without this the app's
// report would be duplicated by the scheduler right after it.
//
// The coordinator still reads the attributes (a ZCL read is answered from the
// same shared structure), so the value stays available on demand.
#define BATTERY_REPORT_MIN_INTERVAL REPORTING_MINIMUM_NOT_SET
#define BATTERY_REPORT_MAX_INTERVAL REPORTING_MAXIMUM_TURNED_OFF

tsReports asDefaultReports[ZCL_NUMBER_OF_REPORTS] = {
    {
        GENERAL_CLUSTER_ID_POWER_CONFIGURATION,
        FALSE,
        {
            0,
            E_ZCL_UINT8,
            E_CLD_PWRCFG_ATTR_ID_BATTERY_VOLTAGE,
            BATTERY_REPORT_MIN_INTERVAL,
            BATTERY_REPORT_MAX_INTERVAL,
            0,
            {1},
        },
    },
    {
        GENERAL_CLUSTER_ID_POWER_CONFIGURATION,
        FALSE,
        {
            0,
            E_ZCL_UINT8,
            E_CLD_PWRCFG_ATTR_ID_BATTERY_PERCENTAGE_REMAINING,
            BATTERY_REPORT_MIN_INTERVAL,
            BATTERY_REPORT_MAX_INTERVAL,
            0,
            {1},
        },
    },
};

// Writes the report configuration of every battery attribute into the ZCL
// report table with reporting switched off (see the comment above).
//
// eZCL_CreateLocalReport() replaces an existing record for the same
// attribute, so calling this also undoes a configuration the coordinator
// pushed into the table - see vRestoreBatteryReportingDisabled().
PRIVATE void vCreateDisabledBatteryReports(void)
{
    uint16 u16AttributeEnum;
    uint16 u16ClusterId;
    bool_t bManufacturerSpecific;
    teZCL_Status eStatus;
    int i;

    tsZCL_AttributeReportingConfigurationRecord *psAttributeReportingConfigurationRecord;

    for (i = 0; i < ZCL_NUMBER_OF_REPORTS; i++)
    {
        u16AttributeEnum = asDefaultReports[i].sAttributeReportingConfigurationRecord.u16AttributeEnum;
        u16ClusterId = asDefaultReports[i].u16ClusterID;
        bManufacturerSpecific = asDefaultReports[i].bManufacturerSpecific;
        psAttributeReportingConfigurationRecord = &(asDefaultReports[i].sAttributeReportingConfigurationRecord);
        DBG_vPrintf(TRACE_REPORT, "REPORT: Cluster %04x Attribute %04x Min %d Max %d IntV %d Direct %d Change %d ManuSpecific %d\n",
                    u16ClusterId,
                    u16AttributeEnum,
                    asDefaultReports[i].sAttributeReportingConfigurationRecord.u16MinimumReportingInterval,
                    asDefaultReports[i].sAttributeReportingConfigurationRecord.u16MaximumReportingInterval,
                    asDefaultReports[i].sAttributeReportingConfigurationRecord.u16TimeoutPeriodField,
                    asDefaultReports[i].sAttributeReportingConfigurationRecord.u8DirectionIsReceived,
                    asDefaultReports[i].sAttributeReportingConfigurationRecord.uAttributeReportableChange.zint8ReportableChange,
                    bManufacturerSpecific);
        eStatus = eZCL_CreateLocalReport(sDeviceConfig.u8BasicEndpoint, u16ClusterId, bManufacturerSpecific, TRUE, psAttributeReportingConfigurationRecord);
        if (eStatus != E_ZCL_SUCCESS)
        {
            DBG_vPrintf(TRACE_REPORT, "REPORT: eZCL_CreateLocalReport failed with status %d\n", eStatus);
        }
    }
}

PUBLIC void vMakeSupportedAttributesReportable(void)
{
    vCreateDisabledBatteryReports();
}

/**
 * Puts the battery attributes back to "reporting off" in the ZCL report
 * table.
 *
 * This is called from the endpoint callback when the coordinator sends a
 * Configure Reporting command for the PowerConfiguration cluster. The SDK
 * stores the incoming configuration in the report table BEFORE it calls the
 * user callback (vZCL_HandleConfigureReportingCommand() calls eZCLAddReport()
 * and only then pCallBackFunctions()), so the coordinator's configuration is
 * already in the table by the time we get here.
 *
 * Writing our own configuration back replaces it, which keeps the ZCL report
 * scheduler switched off for these attributes - the app publishes the battery
 * itself, and a scheduler report would be a duplicate of that report.
 *
 * The Configure Reporting Response is not affected: it is built by the SDK
 * from the command status, not from the report table.
 */
PUBLIC void vRestoreBatteryReportingDisabled(void)
{
    DBG_vPrintf(TRACE_REPORT, "REPORT: Coordinator configured reporting, switching the battery attributes back off\n");
    vCreateDisabledBatteryReports();
}
