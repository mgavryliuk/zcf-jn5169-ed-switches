/*
 * flow_scenarios.c - drives the real application code through the
 * reset/join flow and reports what the application did.
 *
 * The application sources are the real production sources, linked against
 * the real ZCL and the real BDB. Only the Zigbee stack, the PDM and the
 * hardware are modelled (flow_model.c), so every state transition below is
 * the one the firmware would really make.
 *
 * Each scenario sets up the PDM contents, runs the real boot sequence, then
 * feeds the events the stack would deliver. The results are printed so that
 * the failure points, the stalls and the loops can be compared.
 */

#include <jendefs.h>
#include <stdio.h>
#include <string.h>

#include "bdb_api.h"
#include "zcl.h"
#include "zps_apl_af.h"
#include "zps_apl_zdo.h"
#include "ZQueue.h"

#include "app_events.h"
#include "app_init.h"
#include "app_node.h"
#include "app_resources.h"
#include "device_config.h"

#include "flow_model.h"

static const char *pcszStateName(uint8 u8State)
{
    switch (u8State)
    {
    case 0: return "E_NO_NETWORK";
    case 1: return "E_JOINING";
    case 2: return "E_JOINED";
    case 3: return "E_JOIN_REQUESTED";
    default: return "E?";
    }
}

/* ------------------------------------------------------------------ */
/* Stack event injection                                               */
/* ------------------------------------------------------------------ */

static void vDeliverBdbEvent(BDB_teBdbEventType eType)
{
    BDB_tsBdbEvent sEvent;
    memset(&sEvent, 0, sizeof(sEvent));
    sEvent.eEventType = eType;
    APP_vBdbCallback(&sEvent);
}

/* The leave confirmation, as the stack delivers it to the BDB. */
static void vDeliverLeaveConfirm(uint64 u64ExtAddr, uint8 u8Status)
{
    BDB_tsBdbEvent sEvent;
    memset(&sEvent, 0, sizeof(sEvent));
    sEvent.eEventType = BDB_EVENT_ZPSAF;
    sEvent.uEventData.sZpsAfEvent.u8EndPoint = sDeviceConfig.u8ZdoEndpoint;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.eType = ZPS_EVENT_NWK_LEAVE_CONFIRM;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.uEvent.sNwkLeaveConfirmEvent.eStatus = u8Status;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.uEvent.sNwkLeaveConfirmEvent.u64ExtAddr = u64ExtAddr;
    APP_vBdbCallback(&sEvent);
}

/* The leave indication, as the coordinator sends it. */
static void vDeliverLeaveIndication(uint64 u64ExtAddr, uint8 u8Rejoin)
{
    BDB_tsBdbEvent sEvent;
    memset(&sEvent, 0, sizeof(sEvent));
    sEvent.eEventType = BDB_EVENT_ZPSAF;
    sEvent.uEventData.sZpsAfEvent.u8EndPoint = sDeviceConfig.u8ZdoEndpoint;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.eType = ZPS_EVENT_NWK_LEAVE_INDICATION;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.uEvent.sNwkLeaveIndicationEvent.u64ExtAddr = u64ExtAddr;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.uEvent.sNwkLeaveIndicationEvent.u8Rejoin = u8Rejoin;
    APP_vBdbCallback(&sEvent);
}

/* ------------------------------------------------------------------ */
/* Boot                                                                */
/* ------------------------------------------------------------------ */

/* Runs the boot sequence. The PDM contents stay in the model, so the next
 * call sees what the previous one wrote - that is the reboot. */
static void vBoot(void)
{
    memset(&g_Flow, 0, sizeof(g_Flow));
    /* The ADC of the board: the same reading the earlier model returned
     * as a constant. */
    g_Flow.u16AdcValue = 3000;
    g_Flow.eLeaveMode = FLOW_LEAVE_OK;
    g_Flow.eSteerMode = FLOW_STEER_OK;
    g_FlowRebootRequested = 0;
    /* The real order comes from app_main.c: the resources (the timers and
     * the queues) are set up first, then the application is initialised. */
    APP_vInitResources();
    APP_vInitialise(NULL);
    /* The BDB reports a successful initialisation once the stack is up. */
    vDeliverBdbEvent(BDB_EVENT_INIT_SUCCESS);
    APP_vProcessEvents();
}

/* ------------------------------------------------------------------ */
/* Reporting                                                           */
/* ------------------------------------------------------------------ */

typedef struct
{
    uint8 u8HasNodeState;
    uint8 u8NodeState;
    uint8 u8HasConfig;
    uint8 u8ConfigMode;
    uint8 u8ConfigPreventReset;
    uint32 u32LeaveRequests;
    uint32 u32SwResets;
    uint32 u32KeepAlives;
    uint32 u32Polls;
    uint32 u32ConfigResets;
    uint32 u32NodeStateSaves;
    uint32 u32QueueWaiting;
} tsSnapshot;

static void vSnapshot(tsSnapshot *psSnap)
{
    memset(psSnap, 0, sizeof(*psSnap));
    psSnap->u8HasNodeState = Flow_u8GetPdmHasNodeState();
    psSnap->u8NodeState = Flow_u8GetPdmNodeStateValue();
    psSnap->u8HasConfig = g_Flow.u8PdmHasConfig;
    psSnap->u8ConfigMode = g_Flow.u8ConfigMode;
    psSnap->u8ConfigPreventReset = g_Flow.u8ConfigPreventReset;
    psSnap->u32LeaveRequests = g_Flow.u32LeaveRequests;
    psSnap->u32SwResets = g_Flow.u32SwResets;
    psSnap->u32KeepAlives = g_Flow.u32KeepAlives;
    psSnap->u32Polls = g_Flow.u32Polls;
    psSnap->u32ConfigResets = g_Flow.u32ConfigResets;
    psSnap->u32NodeStateSaves = g_Flow.u32NodeStateSaves;
    psSnap->u32QueueWaiting = APP_msgAppEvents.u32MessageWaiting;
}

static void vPrint(const char *pcszStep, const tsSnapshot *psSnap)
{
    printf("  %-32s state=%-16s pdm=%s(%d) leave=%u reset=%u ka=%u poll=%u cfg(mode=%u prevent=%u del=%u) saves=%u q=%u\n",
           pcszStep,
           pcszStateName(eGetNodeState()),
           pcszStateName(psSnap->u8NodeState),
           psSnap->u8NodeState,
           psSnap->u32LeaveRequests,
           psSnap->u32SwResets,
           psSnap->u32KeepAlives,
           psSnap->u32Polls,
           psSnap->u8ConfigMode,
           psSnap->u8ConfigPreventReset,
           psSnap->u32ConfigResets,
           psSnap->u32NodeStateSaves,
           psSnap->u32QueueWaiting);
}

/* ------------------------------------------------------------------ */
/* Scenarios                                                           */
/* ------------------------------------------------------------------ */

/* S1: the user holds the side button while the device is on a network.
 * The leave is confirmed, the network records are reset, the join request
 * is remembered, the device reboots and the steering starts after the boot.
 */
static void vScenarioNormalReset(void)
{
    tsSnapshot sSnap;
    printf("S1 normal reset (joined -> leave -> reboot -> steering)\n");

    Flow_vSetPdmNodeState(1, 2);                       /* E_JOINED */
    Flow_vSetPdmConfig(1, 0, 0);                       /* mode TOGGLE */
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();
    vSnapshot(&sSnap); vPrint("after boot", &sSnap);

    APP_vSendResetDeviceEvent();
    APP_vProcessEvents();
    vSnapshot(&sSnap); vPrint("after reset event", &sSnap);

    vDeliverLeaveConfirm(0, 0);
    vSnapshot(&sSnap); vPrint("after leave confirm", &sSnap);
    printf("     reboot requested: %s\n", g_FlowRebootRequested ? "yes" : "no");

    /* The reboot: the PDM survives, the RAM does not. */
    vBoot();
    vSnapshot(&sSnap); vPrint("after reboot", &sSnap);

    vDeliverBdbEvent(BDB_EVENT_NWK_STEERING_SUCCESS);
    vSnapshot(&sSnap); vPrint("after steering success", &sSnap);
}

/* S2: the leave never comes back. The device waits, the state stays
 * E_JOINED and the request is never stored.
 */
static void vScenarioLeaveNoConfirm(void)
{
    tsSnapshot sSnap;
    printf("S2 leave without confirmation\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();

    APP_vSendResetDeviceEvent();
    APP_vProcessEvents();
    vSnapshot(&sSnap); vPrint("after reset event", &sSnap);
    printf("     state=%s reboot=%u keepAlive=%u\n",
           pcszStateName(eGetNodeState()), g_Flow.u32SwResets, g_Flow.u32KeepAlives);
}

/* S3: the coordinator removes the device. The network records are reset
 * and the device reboots, but no join request is stored.
 */
static void vScenarioCoordinatorLeave(void)
{
    tsSnapshot sSnap;
    printf("S3 leave indication from the coordinator\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();

    vDeliverLeaveIndication(0, 0);
    vSnapshot(&sSnap); vPrint("after leave indication", &sSnap);
    printf("     reboot requested: %s\n", g_FlowRebootRequested ? "yes" : "no");

    vBoot();
    vSnapshot(&sSnap); vPrint("after reboot", &sSnap);
}

/* S4: the steering fails. The join request has to be dropped, otherwise
 * the device would search again on every wake-up.
 */
static void vScenarioSteeringFailure(void)
{
    tsSnapshot sSnap;
    printf("S4 steering failure (NO_NETWORK)\n");

    Flow_vSetPdmNodeState(1, 3);                       /* E_JOIN_REQUESTED */
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();
    vSnapshot(&sSnap); vPrint("after boot", &sSnap);

    vDeliverBdbEvent(BDB_EVENT_NO_NETWORK);
    vSnapshot(&sSnap); vPrint("after NO_NETWORK", &sSnap);

    /* The next power cycle must not start the search again. */
    vBoot();
    vSnapshot(&sSnap); vPrint("after next boot", &sSnap);
}

/* S5: the join fails with a TCLK error. This event is not handled by the
 * application - the question is what happens to the stored request.
 */
static void vScenarioJoinFailure(void)
{
    tsSnapshot sSnap;
    printf("S5 join failure (NWK_JOIN_FAILURE)\n");

    Flow_vSetPdmNodeState(1, 3);                       /* E_JOIN_REQUESTED */
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();
    vSnapshot(&sSnap); vPrint("after boot", &sSnap);

    vDeliverBdbEvent(BDB_EVENT_NWK_JOIN_FAILURE);
    vSnapshot(&sSnap); vPrint("after JOIN_FAILURE", &sSnap);

    /* The next power cycle: is the search started again? */
    vBoot();
    vSnapshot(&sSnap); vPrint("after next boot", &sSnap);
}

/* S6: the reset protection is on. The reset must be ignored.
 */
static void vScenarioPreventReset(void)
{
    tsSnapshot sSnap;
    printf("S6 reset prevention enabled\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 2, 1);                       /* mode MULTISTATE, prevent reset */
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();
    vSnapshot(&sSnap); vPrint("after boot", &sSnap);

    APP_vSendResetDeviceEvent();
    APP_vProcessEvents();
    vSnapshot(&sSnap); vPrint("after reset event", &sSnap);
}

/* S7: the settings must survive the whole reset flow.
 */
static void vScenarioSettingsSurvive(void)
{
    tsSnapshot sSnap;
    printf("S7 settings survive the reset\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 2, 0);                       /* mode MULTISTATE */
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();

    APP_vSendResetDeviceEvent();
    APP_vProcessEvents();
    vDeliverLeaveConfirm(0, 0);
    vSnapshot(&sSnap); vPrint("after leave confirm", &sSnap);

    vBoot();
    vSnapshot(&sSnap); vPrint("after reboot", &sSnap);
    printf("     settings kept: mode=%u preventReset=%u configDeletes=%u\n",
           g_Flow.u8ConfigMode, g_Flow.u8ConfigPreventReset, g_Flow.u32ConfigResets);
}

/* S8: the PDM belongs to another firmware. The network records are reset,
 * the settings are kept.
 */
static void vScenarioFormatMismatch(void)
{
    tsSnapshot sSnap;
    printf("S8 PDM format mismatch\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 1, 1);                       /* mode MOMENTARY, prevent reset */
    Flow_vSetPdmFormat(0, 0);                          /* no marker */
    vBoot();
    vSnapshot(&sSnap); vPrint("after boot", &sSnap);
    printf("     settings kept: mode=%u preventReset=%u\n",
           g_Flow.u8ConfigMode, g_Flow.u8ConfigPreventReset);
}

/* S9: the PDM cannot be written. The state that the application believes
 * in and the state that is stored drift apart.
 */
static void vScenarioPdmSaveFails(void)
{
    tsSnapshot sSnap;
    printf("S9 PDM save fails\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    g_Flow.bPdmSaveFails = 1;
    vBoot();
    vSnapshot(&sSnap); vPrint("after boot", &sSnap);

    APP_vSendResetDeviceEvent();
    APP_vProcessEvents();
    vDeliverLeaveConfirm(0, 0);
    vSnapshot(&sSnap); vPrint("after leave confirm", &sSnap);

    g_Flow.bPdmSaveFails = 0;
    vBoot();
    vSnapshot(&sSnap); vPrint("after reboot", &sSnap);
}

/* S10: the device is not on a network and the user presses the side
 * button: the search is started right away, without a reboot.
 */
static void vScenarioResetWhileNotJoined(void)
{
    tsSnapshot sSnap;
    printf("S10 reset while not on a network\n");

    Flow_vSetPdmNodeState(1, 0);                       /* E_NO_NETWORK */
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();

    APP_vSendResetDeviceEvent();
    APP_vProcessEvents();
    vSnapshot(&sSnap); vPrint("after reset event", &sSnap);
    printf("     reboot requested: %s\n", g_FlowRebootRequested ? "yes" : "no");
}

/* S11: the wake-up with a stored join request.
 */
static void vScenarioWakeUpWithPendingRequest(void)
{
    tsSnapshot sSnap;
    printf("S11 wake-up with a pending join request\n");

    Flow_vSetPdmNodeState(1, 3);                       /* E_JOIN_REQUESTED */
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();
    vSnapshot(&sSnap); vPrint("after boot", &sSnap);

    APP_vSendWakeUpEvent();
    APP_vProcessEvents();
    vSnapshot(&sSnap); vPrint("after wake-up", &sSnap);
}

/* S12: the queue overflows. The app queue holds ten events, so the
 * eleventh one is lost.
 */
static void vScenarioQueueOverflow(void)
{
    tsSnapshot sSnap;
    int i;
    printf("S12 app event queue overflow\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();

    for (i = 0; i < 15; i++)
    {
        APP_vSendResetDeviceEvent();
    }
    vSnapshot(&sSnap); vPrint("after 15 reset events", &sSnap);

    APP_vProcessEvents();
    vSnapshot(&sSnap); vPrint("after processing", &sSnap);
    printf("     leave requests: %u (queue holds 10)\n", g_Flow.u32LeaveRequests);
}

/* S13: the leave request itself fails. The application has to force the
 * reset, or it stays on the network.
 */
static void vScenarioLeaveRequestFails(void)
{
    tsSnapshot sSnap;
    printf("S13 the leave request is refused\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();

    g_Flow.eLeaveMode = FLOW_LEAVE_FAIL;
    APP_vSendResetDeviceEvent();
    APP_vProcessEvents();
    vSnapshot(&sSnap); vPrint("after reset event", &sSnap);
    printf("     reboot requested: %s\n", g_FlowRebootRequested ? "yes" : "no");
}

/* S14: the reset while a join request is pending - is that a loop?
 */
static void vScenarioResetWhileJoining(void)
{
    tsSnapshot sSnap;
    int i;
    printf("S14 reset while a join request is pending\n");

    Flow_vSetPdmNodeState(1, 3);                       /* E_JOIN_REQUESTED */
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();

    for (i = 0; i < 5; i++)
    {
        APP_vSendResetDeviceEvent();
        APP_vProcessEvents();
        vSnapshot(&sSnap); vPrint("after reset event", &sSnap);
    }
    printf("     leave requests: %u, swResets: %u\n",
           g_Flow.u32LeaveRequests, g_Flow.u32SwResets);
}

/* S15: the button mode is read back after the boot.
 */
static void vScenarioModeReadBack(void)
{
    tsSnapshot sSnap;
    printf("S15 the button mode is read back after the boot\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 1, 0);                       /* mode MOMENTARY */
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();
    vSnapshot(&sSnap); vPrint("after boot", &sSnap);
    printf("     mode read back: %u\n", g_Flow.u8ConfigMode);
}

/* S16: the device is on a network and the join request arrives anyway.
 */
static void vScenarioJoinEventWhileJoined(void)
{
    tsSnapshot sSnap;
    printf("S16 join event while the device is joined\n");

    Flow_vSetPdmNodeState(1, 2);
    Flow_vSetPdmConfig(1, 0, 0);
    Flow_vSetPdmFormat(1, 0x5A430001);
    vBoot();

    APP_vSendJoinEvent();
    APP_vProcessEvents();
    vSnapshot(&sSnap); vPrint("after join event", &sSnap);
    printf("     leave requests: %u swResets: %u\n",
           g_Flow.u32LeaveRequests, g_Flow.u32SwResets);
}

/* ------------------------------------------------------------------ */

int main(void)
{
    printf("=== WXKG11LM reset/join flow, real application code ===\n");
    vScenarioNormalReset();
    vScenarioLeaveNoConfirm();
    vScenarioCoordinatorLeave();
    vScenarioSteeringFailure();
    vScenarioJoinFailure();
    vScenarioPreventReset();
    vScenarioSettingsSurvive();
    vScenarioFormatMismatch();
    vScenarioPdmSaveFails();
    vScenarioResetWhileNotJoined();
    vScenarioWakeUpWithPendingRequest();
    vScenarioQueueOverflow();
    vScenarioLeaveRequestFails();
    vScenarioResetWhileJoining();
    vScenarioModeReadBack();
    vScenarioJoinEventWhileJoined();
    printf("=== done ===\n");
    return 0;
}
