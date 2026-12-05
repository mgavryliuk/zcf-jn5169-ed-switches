#ifndef FLOW_TYPES_H
#define FLOW_TYPES_H

#include <stdint.h>

/* what the stack does in response to the application */
typedef struct
{
    uint8_t bLeaveFails;       /* the leave request is refused by the stack */
    uint8_t bSteeringRejected; /* the BDB refuses a second steering */
    uint8_t bPdmFull;          /* PDM_eSaveRecordData() fails */
    uint8_t bPdmFormatMismatch; /* the PDM was not written by this firmware */
    uint8_t bTimerWakeUp;      /* the wake-up came from the hardware timer */
} teFlowModel;

/* what the application asked the stack to do */
typedef struct
{
    int iLeaveRequests;
    int iSteeringRequests;
    int iSwResets;
    int iNetworkResets;
    int iKeepAlives;
    int iOnOffCommands;
    int iReports;
    int iPollingStarts;
    int iBatteryReports;
    int iNetworkUps;
    int iBlinks;
    int iConfigResets;
} teFlowCounts;

extern teFlowModel g_Flow;
extern teFlowCounts g_Counts;

#endif /* FLOW_TYPES_H */
