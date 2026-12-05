#ifndef FLOW_H
#define FLOW_H

#include <stdint.h>

/* ---------------------------------------------------------------------------
 * Model of the Zigbee stack + PDM, driven by the test script.
 *
 * The application files (app_node.c, app_events.c) are the REAL production
 * sources. Everything below is the environment they run in:
 *   - a PDM store that survives a simulated reboot,
 *   - a Zigbee stack whose answers are scripted by the test,
 *   - a BDB whose events are delivered on demand.
 * ------------------------------------------------------------------------- */

/* PDM record ids used by the application */
#define FLOW_PDM_ID_NODE_STATE 0x8
#define FLOW_PDM_ID_CONFIGURATION 0x9
#define FLOW_PDM_ID_FORMAT 0xA

/* scripted stack answers */
typedef enum
{
    FLOW_LEAVE_OK = 0,       /* ZPS_eAplZdoLeaveNetwork() succeeds        */
    FLOW_LEAVE_FAIL,         /* the leave request is refused              */
    FLOW_LEAVE_NO_CONFIRM,   /* the leave is accepted but never confirmed */
} teFlowLeaveMode;

typedef enum
{
    FLOW_STEER_OK = 0,       /* BDB reports NWK_STEERING_SUCCESS           */
    FLOW_STEER_NO_NETWORK,   /* BDB reports NO_NETWORK (terminal failure) */
    FLOW_STEER_SILENT,       /* the steering never reports anything       */
    FLOW_STEER_REJECT,       /* BDB_eNsStartNwkSteering() returns an error */
    FLOW_STEER_JOIN_FAILURE, /* BDB reports NWK_JOIN_FAILURE (TCLK error)  */
} teFlowSteerMode;

typedef struct
{
    /* --- PDM ------------------------------------------------------------- */
    uint8_t u8PdmHasNodeState;
    uint8_t u8NodeState;      /* teNodeState value */
    uint8_t u8PdmHasConfig;
    uint8_t u8ConfigMode;     /* teCLD_ButtonMode */
    uint8_t u8ConfigPreventReset;
    uint8_t u8PdmHasFormat;
    uint32_t u32Format;
    uint8_t bPdmSaveFails;    /* PDM_eSaveRecordData() fails              */
    uint8_t bPdmReadFails;    /* PDM_eReadDataFromRecord() fails          */

    /* --- scripted stack -------------------------------------------------- */
    teFlowLeaveMode eLeaveMode;
    teFlowSteerMode eSteerMode;

    /* --- observations ---------------------------------------------------- */
    uint32_t u32LeaveRequests;
    uint32_t u32SteerRequests;
    uint32_t u32SwResets;
    uint32_t u32KeepAlives;
    uint32_t u32OnOffCommands;
    uint32_t u32Reports;
    uint32_t u32BatteryReports;
    uint32_t u32PollingStarts;
    uint32_t u32NetworkUps;
    uint32_t u32Blinks;
    uint32_t u32ConfigResets;
    uint32_t u32JoinEvents;
    uint32_t u32EventsQueued;
    uint32_t u32QueueOverflows;

    /* the state the application believes it is in */
    uint8_t u8AppState;       /* last observed teNodeState */
} teFlow;

extern teFlow g_Flow;

/* PDM access used by the application */
uint8_t Flow_u8PdmGetNodeState(void);
void Flow_vPdmSetNodeState(uint8_t u8State);
uint8_t Flow_u8PdmGetConfigMode(void);
uint8_t Flow_u8PdmGetPreventReset(void);
void Flow_vPdmSetConfig(uint8_t u8Mode, uint8_t u8PreventReset);
uint32_t Flow_u32PdmGetFormat(void);
void Flow_vPdmSetFormat(uint32_t u32Format);

/* BDB event delivery, driven by the test script */
void Flow_vDeliverBdbInitSuccess(void);
void Flow_vDeliverSteerResult(void);
void Flow_vDeliverLeaveConfirm(uint64_t u64ExtAddr, uint8_t u8Status);
void Flow_vDeliverLeaveIndication(uint64_t u64ExtAddr, uint8_t u8Rejoin);

/* Reboot simulation: vAHI_SwReset() in the model must return to the test
 * instead of resetting the processor, so that the test can re-run the
 * application boot sequence with the PDM contents intact. */
extern int g_FlowRebootRequested;
void Flow_vResetModelForReboot(void);

/* Called by the application when it asks the stack to leave. */
void Flow_vOnLeaveRequested(void);

/* Queue used by the application event queue (real ZQueue semantics). */
typedef struct
{
    uint32_t u32Length;
    uint32_t u32ItemSize;
    uint32_t u32MessageWaiting;
    void *pvHead;
    void *pvWriteTo;
    void *pvReadFrom;
} tsFlowQueue;

#endif /* FLOW_H */
