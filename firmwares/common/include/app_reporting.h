#ifndef APP_REPORTING_H
#define APP_REPORTING_H

#include "zcl.h"
#include "zcl_options.h"

#ifdef DEBUG_REPORT
#define TRACE_REPORT TRUE
#else
#define TRACE_REPORT FALSE
#endif

typedef struct
{
    uint16 u16ClusterID;
    bool_t bManufacturerSpecific;
    tsZCL_AttributeReportingConfigurationRecord sAttributeReportingConfigurationRecord;
} tsReports;

PUBLIC void vMakeSupportedAttributesReportable(void);

// Puts the battery attributes back to "reporting off" in the ZCL report
// table. Called when the coordinator sends a Configure Reporting command for
// the PowerConfiguration cluster: the SDK stores the incoming configuration
// before it calls the user callback, so this is what undoes it.
PUBLIC void vRestoreBatteryReportingDisabled(void);

#endif /* APP_REPORTING_H */
