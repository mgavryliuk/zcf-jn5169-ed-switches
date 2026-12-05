/*
 * Scenario driver for the JN5169 reset/join flow.
 *
 * It drives the REAL application code (app_events.c, app_node.c) against the
 * scripted stack model and looks for:
 *   - rings:   the same action repeated without any progress
 *   - hangs:   a state from which the application never acts again
 *   - faults:  a state that contradicts what the user asked for
 *
 * The device is modelled as the state machine
 *
 *   E_NO_NETWORK ──side button──> E_JOIN_REQUESTED ──steering──> E_JOINED
 *        ^                              |                              |
 *        └──── join failed ─────────────┘                              |
 *        └──────────────── leave confirm ──────────────────────────────┘
 *
 * The driver emulates the boot (the app re-initialises the node from PDM),
 * the main loop and the stack callbacks.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "jendefs.h"
#include "flow_model.h"
#include "app_events.h"
#include "app_node.h"
#include "app_battery.h"

/* ------------------------------------------------------------------ helpers */

static int g_iFailures = 0;
static int g_iChecks = 0;

static void vCheck(const char *pszName, bool_t bOk, const char *pszDetail)
{
    g_iChecks++;
    if (!bOk)
    {
        g_iFailures++;
    }
    printf("  %-6s %-5s %s\n", bOk ? "PASS" : "FAIL", pszName, pszDetail ? pszDetail : "");
}

/* the device as it is after the boot */
static void vBoot(void)
{
    APP_vInitialiseNode();
}

/* the main loop of the application */
static void vMainLoopOnce(void)
{
    APP_vProcessEvents();
}

/* the BDB callback of the application, as the SDK calls it */
static void vBdbEvent(BDB_teBdbEventType eType)
{
    BDB_tsBdbEvent sEvent;
    memset(&sEvent, 0, sizeof(sEvent));
    sEvent.eEventType = eType;
    APP_vBdbCallback(&sEvent);
}

/* the ZDO callbacks of the application, as the SDK delivers them */
static void vZdoLeaveConfirm(uint64 u64ExtAddr)
{
    BDB_tsBdbEvent sEvent;
    ZPS_tsAfEvent sStack;
    memset(&sEvent, 0, sizeof(sEvent));
    memset(&sStack, 0, sizeof(sStack));
    sStack.eType = ZPS_EVENT_NWK_LEAVE_CONFIRM;
    sStack.uEvent.sNwkLeaveConfirmEvent.u64ExtAddr = u64ExtAddr;
    sStack.uEvent.sNwkLeaveConfirmEvent.eStatus = ZPS_E_SUCCESS;
    sEvent.eEventType = BDB_EVENT_ZPSAF;
    sEvent.uEventData.sZpsAfEvent.u8EndPoint = 0;
    sEvent.uEventData.sZpsAfEvent.sStackEvent = sStack;
    APP_vBdbCallback(&sEvent);
}

static void vZdoLeaveIndication(uint64 u64ExtAddr, uint8 u8Rejoin)
{
    BDB_tsBdbEvent sEvent;
    ZPS_tsAfEvent sStack;
    memset(&sEvent, 0, sizeof(sEvent));
    memset(&sStack, 0, sizeof(sStack));
    sStack.eType = ZPS_EVENT_NWK_LEAVE_INDICATION;
    sStack.uEvent.sNwkLeaveIndicationEvent.u64ExtAddr = u64ExtAddr;
    sStack.uEvent.sNwkLeaveIndicationEvent.u8Rejoin = u8Rejoin;
    sEvent.eEventType = BDB_EVENT_ZPSAF;
    sEvent.uEventData.sZpsAfEvent.u8EndPoint = 0;
    sEvent.uEventData.sZpsAfEvent.sStackEvent = sStack;
    APP_vBdbCallback(&sEvent);
}

/* the state of the device in the model */
static teNodeState eState(void)
{
    return eGetNodeState();
}

/* reset the model */
static void vResetModel(void)
{
    memset(&g_Flow, 0, sizeof(g_Flow));
    /* The ADC of the board: the same reading the earlier model returned
     * as a constant. */
    g_Flow.u16AdcValue = 3000;
    memset(&g_Counts, 0, sizeof(g_Counts));
    PDM_eInitialise(0);
    memset(&sCLD_ConfigData, 0, sizeof(sCLD_ConfigData));
}

/* put the device into a network */
static void vSetJoined(bool_t bJoined)
{
    teNodeState eStateLocal = bJoined ? E_JOINED : E_NO_NETWORK;
    PDM_eSaveRecordData(PDM_ID_APP_END_DEVICE, &eStateLocal, sizeof(teNodeState));
}

/* ------------------------------------------------------------------ scenarios */

/* F1: the user resets the network of a joined device.
 * Expected: the device leaves the network, the network records are reset
 * (the settings are kept) and a new network is searched for after the
 * reboot. */
static void vTestF1_ResetJoined(void)
{
    char szDetail[200];
    printf("F1 the side button resets the network of a joined device\n");
    vResetModel();
    vSetJoined(TRUE);
    vBoot();

    APP_vSendResetDeviceEvent();
    vMainLoopOnce();

    snprintf(szDetail, sizeof(szDetail), "leave requests=%d state=%d",
             g_Counts.iLeaveRequests, (int)eState());
    vCheck("F1a", g_Counts.iLeaveRequests == 1 && eState() == E_JOINED, szDetail);

    /* the stack confirms the leave */
    vZdoLeaveConfirm(0UL);
    snprintf(szDetail, sizeof(szDetail), "swresets=%d state=%d networkResets=%d",
             g_Counts.iSwResets, (int)eState(), g_Counts.iNetworkResets);
    vCheck("F1b", g_Counts.iSwResets == 1 && eState() == E_JOIN_REQUESTED, szDetail);

    /* the reboot: the state survives in PDM */
    vBoot();
    snprintf(szDetail, sizeof(szDetail), "after the reboot the state=%d", (int)eState());
    vCheck("F1c", eState() == E_JOIN_REQUESTED, szDetail);

    /* the deferred steering is started after the boot */
    vBdbEvent(BDB_EVENT_INIT_SUCCESS);
    vMainLoopOnce();
    snprintf(szDetail, sizeof(szDetail), "steering requests=%d", g_Counts.iSteeringRequests);
    vCheck("F1d", g_Counts.iSteeringRequests == 1, szDetail);

    /* the steering finds nothing */
    vBdbEvent(BDB_EVENT_NO_NETWORK);
    snprintf(szDetail, sizeof(szDetail), "state=%d (expected E_NO_NETWORK)", (int)eState());
    vCheck("F1e", eState() == E_NO_NETWORK, szDetail);
}

/* F2: the settings must survive the reset */
static void vTestF2_SettingsSurvive(void)
{
    char szDetail[200];
    printf("F2 the button mode and the reset protection survive the reset\n");
    vResetModel();
    vSetJoined(TRUE);
    sCLD_ConfigData.eButtonMode = E_CLD_BUTTON_MODE_MULTISTATE_INPUT;
    sCLD_ConfigData.bPreventReset = TRUE;
    vBoot();

    APP_vSendResetDeviceEvent();
    vMainLoopOnce();
    vZdoLeaveConfirm(0UL);
    vBoot();

    /* the configuration record was not deleted */
    uint16 u16BytesRead = 0;
    tsCLD_Configuration sRead;
    memset(&sRead, 0, sizeof(sRead));
    PDM_eReadDataFromRecord(PDM_ID_CONFIGURATION_CLUSTER, &sRead, sizeof(sRead), &u16BytesRead);
    snprintf(szDetail, sizeof(szDetail), "mode=%d preventReset=%d configResets=%d",
             (int)sRead.eButtonMode, (int)sRead.bPreventReset, g_Counts.iConfigResets);
    vCheck("F2a", sRead.eButtonMode == E_CLD_BUTTON_MODE_MULTISTATE_INPUT &&
                   sRead.bPreventReset == TRUE && g_Counts.iConfigResets == 0,
           szDetail);
}

/* F3: the reset protection blocks the reset while the device is in a
 * network */
static void vTestF3_PreventReset(void)
{
    char szDetail[200];
    printf("F3 the reset protection blocks the reset in a network\n");
    vResetModel();
    vSetJoined(TRUE);
    sCLD_ConfigData.eButtonMode = E_CLD_BUTTON_MODE_TOGGLE;
    sCLD_ConfigData.bPreventReset = TRUE;
    vBoot();

    APP_vSendResetDeviceEvent();
    vMainLoopOnce();

    snprintf(szDetail, sizeof(szDetail), "leave requests=%d swresets=%d state=%d",
             g_Counts.iLeaveRequests, g_Counts.iSwResets, (int)eState());
    vCheck("F3a", g_Counts.iLeaveRequests == 0 && g_Counts.iSwResets == 0 &&
                   eState() == E_JOINED,
           szDetail);
}

/* F4: the device is not in a network and the user presses the side button.
 * Expected: the network records are reset and the steering starts at once,
 * without a reboot. */
static void vTestF4_ResetWithoutNetwork(void)
{
    char szDetail[200];
    printf("F4 the side button on a device that is not in a network\n");
    vResetModel();
    vSetJoined(FALSE);
    vBoot();

    APP_vSendResetDeviceEvent();
    vMainLoopOnce();

    snprintf(szDetail, sizeof(szDetail), "steering=%d swresets=%d state=%d",
             g_Counts.iSteeringRequests, g_Counts.iSwResets, (int)eState());
    vCheck("F4a", g_Counts.iSteeringRequests == 1 && g_Counts.iSwResets == 0, szDetail);
}

/* F5: RING - the steering fails, the device wakes up again and again.
 * The join request must be dropped, otherwise every wake-up starts a new
 * search (16 channels of radio activity) and the battery is drained. */
static void vTestF5_NoRingAfterFailedJoin(void)
{
    char szDetail[200];
    printf("F5 the failed join must not be repeated on every wake-up\n");
    vResetModel();
    vSetJoined(FALSE);
    vBoot();

    /* the user asks for a reset */
    APP_vSendResetDeviceEvent();
    vMainLoopOnce();

    /* the steering finds nothing */
    vBdbEvent(BDB_EVENT_NO_NETWORK);

    /* the device sleeps and wakes up again (timer wake) */
    g_Flow.bTimerWakeUp = TRUE;
    APP_vSendWakeUpEvent();
    vMainLoopOnce();

    /* and the wake-up does not start a new search */
    snprintf(szDetail, sizeof(szDetail), "steering requests=%d state=%d",
             g_Counts.iSteeringRequests, (int)eState());
    vCheck("F5a", g_Counts.iSteeringRequests == 1 && eState() == E_NO_NETWORK, szDetail);

    /* and a reboot does not start a new search either */
    vBoot();
    vBdbEvent(BDB_EVENT_INIT_SUCCESS);
    vMainLoopOnce();
    snprintf(szDetail, sizeof(szDetail), "after a reboot the steering requests=%d",
             g_Counts.iSteeringRequests);
    vCheck("F5b", g_Counts.iSteeringRequests == 1, szDetail);
}

/* F6: RING - the join succeeds and the device is in the network again */
static void vTestF6_JoinSucceeds(void)
{
    char szDetail[200];
    printf("F6 the search ends in a successful join\n");
    vResetModel();
    vSetJoined(TRUE);
    vBoot();

    APP_vSendResetDeviceEvent();
    vMainLoopOnce();
    vZdoLeaveConfirm(0UL);
    vBoot();
    vBdbEvent(BDB_EVENT_INIT_SUCCESS);
    vMainLoopOnce();

    vBdbEvent(BDB_EVENT_NWK_STEERING_SUCCESS);
    snprintf(szDetail, sizeof(szDetail), "state=%d (expected E_JOINED) networkUps=%d",
             (int)eState(), g_Counts.iNetworkUps);
    vCheck("F6a", eState() == E_JOINED, szDetail);
}

/* F7: the leave request is refused by the stack */
static void vTestF7_LeaveFails(void)
{
    char szDetail[200];
    printf("F7 the stack refuses the leave request\n");
    vResetModel();
    vSetJoined(TRUE);
    g_Flow.bLeaveFails = TRUE;
    vBoot();

    APP_vSendResetDeviceEvent();
    vMainLoopOnce();

    snprintf(szDetail, sizeof(szDetail), "swresets=%d state=%d",
             g_Counts.iSwResets, (int)eState());
    vCheck("F7a", g_Counts.iSwResets == 1 && eState() == E_JOIN_REQUESTED, szDetail);
}

/* F8: PDM is full - the state cannot be saved */
static void vTestF8_PdmFull(void)
{
    char szDetail[200];
    printf("F8 the PDM is full when the state has to be saved\n");
    vResetModel();
    vSetJoined(TRUE);
    vBoot();

    g_Flow.bPdmFull = TRUE;
    APP_vSendResetDeviceEvent();
    vMainLoopOnce();
    vZdoLeaveConfirm(0UL);

    /* the state in RAM is E_JOIN_REQUESTED, but it could not be saved */
    snprintf(szDetail, sizeof(szDetail), "state in RAM=%d", (int)eState());
    vCheck("F8a", eState() == E_JOIN_REQUESTED, szDetail);

    /* the reboot brings back the old state: the search is not started */
    g_Flow.bPdmFull = FALSE;
    vBoot();
    vBdbEvent(BDB_EVENT_INIT_SUCCESS);
    vMainLoopOnce();
    snprintf(szDetail, sizeof(szDetail), "after the reboot the state=%d steering=%d",
             (int)eState(), g_Counts.iSteeringRequests);
    vCheck("F8b", eState() == E_JOINED && g_Counts.iSteeringRequests == 0, szDetail);
}

/* F9: the coordinator removes the device from the network */
static void vTestF9_RemovedByCoordinator(void)
{
    char szDetail[200];
    printf("F9 the coordinator removes the device from the network\n");
    vResetModel();
    vSetJoined(TRUE);
    vBoot();

    vZdoLeaveIndication(0UL, 0);

    snprintf(szDetail, sizeof(szDetail), "swresets=%d state=%d steering=%d",
             g_Counts.iSwResets, (int)eState(), g_Counts.iSteeringRequests);
    vCheck("F9a", g_Counts.iSwResets == 1 && eState() == E_NO_NETWORK &&
                   g_Counts.iSteeringRequests == 0,
           szDetail);
}

/* F10: the rejoin fails - the device must not get stuck */
static void vTestF10_RejoinFailure(void)
{
    char szDetail[200];
    printf("F10 the rejoin fails\n");
    vResetModel();
    vSetJoined(TRUE);
    vBoot();

    /* the boot of a joined device starts a rejoin */
    vBdbEvent(BDB_EVENT_REJOIN_FAILURE);
    snprintf(szDetail, sizeof(szDetail), "state=%d", (int)eState());
    vCheck("F10a", eState() == E_JOINED, szDetail);
}

/* F11: the button events are ignored while the device is not in a network */
static void vTestF11_ButtonEventsNeedNetwork(void)
{
    char szDetail[200];
    printf("F11 the button events need a network\n");
    vResetModel();
    vSetJoined(FALSE);
    vBoot();

    APP_vSendButtonEvent(2, BUTTON_TOGGLE_ACTION);
    vMainLoopOnce();

    snprintf(szDetail, sizeof(szDetail), "onOff commands=%d reports=%d battery reports=%d",
             g_Counts.iOnOffCommands, g_Counts.iReports, g_Counts.iBatteryReports);
    vCheck("F11a", g_Counts.iOnOffCommands == 0 && g_Counts.iReports == 0, szDetail);
}

/* F12: RING - the join fails, the device is rebooted by the watchdog and
 * the request is still pending. The search must not start again. */
static void vTestF12_NoRingAcrossReboots(void)
{
    char szDetail[200];
    int i;
    printf("F12 the search must not be repeated after a reboot\n");
    vResetModel();
    vSetJoined(FALSE);
    vBoot();

    APP_vSendResetDeviceEvent();
    vMainLoopOnce();
    vBdbEvent(BDB_EVENT_NO_NETWORK);

    /* ten reboots in a row */
    for (i = 0; i < 10; i++)
    {
        vBoot();
        vBdbEvent(BDB_EVENT_INIT_SUCCESS);
        vMainLoopOnce();
    }

    snprintf(szDetail, sizeof(szDetail), "steering requests after 10 reboots=%d",
             g_Counts.iSteeringRequests);
    vCheck("F12a", g_Counts.iSteeringRequests == 1, szDetail);
}

/* F13: the join request survives a reboot and the search is started then -
 * this is the intended behaviour of the deferred steering */
static void vTestF13_DeferredSteeringAfterReboot(void)
{
    char szDetail[200];
    printf("F13 the search is started after the reboot\n");
    vResetModel();
    vSetJoined(TRUE);
    vBoot();

    APP_vSendResetDeviceEvent();
    vMainLoopOnce();
    vZdoLeaveConfirm(0UL);
    vBoot();
    vBdbEvent(BDB_EVENT_INIT_SUCCESS);
    vMainLoopOnce();

    snprintf(szDetail, sizeof(szDetail), "steering=%d state=%d",
             g_Counts.iSteeringRequests, (int)eState());
    vCheck("F13a", g_Counts.iSteeringRequests == 1 && eState() == E_JOIN_REQUESTED, szDetail);
}

/* F14: TCLK failure - the BDB reports a join failure, which the application
 * does not handle at all. */
static void vTestF14_TclkFailure(void)
{
    char szDetail[200];
    printf("F14 the BDB reports a join failure (TCLK)\n");
    vResetModel();
    vSetJoined(TRUE);
    vBoot();

    APP_vSendResetDeviceEvent();
    vMainLoopOnce();
    vZdoLeaveConfirm(0UL);
    vBoot();
    vBdbEvent(BDB_EVENT_INIT_SUCCESS);
    vMainLoopOnce();

    /* the TCLK exchange fails: the BDB leaves the old network and reports
       BDB_EVENT_NWK_JOIN_FAILURE */
    vBdbEvent(BDB_EVENT_NWK_JOIN_FAILURE);

    snprintf(szDetail, sizeof(szDetail), "state=%d (expected E_JOIN_REQUESTED)", (int)eState());
    vCheck("F14a", eState() == E_JOIN_REQUESTED, szDetail);

    /* and the leave that the BDB issues resets the records */
    vZdoLeaveConfirm(0UL);
    snprintf(szDetail, sizeof(szDetail), "after the leave confirm state=%d swresets=%d",
             (int)eState(), g_Counts.iSwResets);
    vCheck("F14b", eState() == E_NO_NETWORK && g_Counts.iSwResets == 2, szDetail);
}

/* F15: a second steering request while a steering is running */
static void vTestF15_SteeringRejected(void)
{
    char szDetail[200];
    printf("F15 the BDB refuses a second steering\n");
    vResetModel();
    vSetJoined(FALSE);
    vBoot();

    g_Flow.bSteeringRejected = TRUE;
    APP_vSendResetDeviceEvent();
    vMainLoopOnce();

    /* the request was refused, so the application believes the search runs */
    snprintf(szDetail, sizeof(szDetail), "steering requests=%d state=%d",
             g_Counts.iSteeringRequests, (int)eState());
    vCheck("F15a", g_Counts.iSteeringRequests == 1 && eState() == E_JOIN_REQUESTED, szDetail);

    /* no event will ever arrive, so the state stays E_JOIN_REQUESTED forever
       and every reboot starts the search again */
    vBoot();
    vBdbEvent(BDB_EVENT_INIT_SUCCESS);
    vMainLoopOnce();
    snprintf(szDetail, sizeof(szDetail), "after the reboot the steering requests=%d state=%d",
             g_Counts.iSteeringRequests, (int)eState());
    vCheck("F15b", g_Counts.iSteeringRequests == 2 && eState() == E_JOIN_REQUESTED, szDetail);
}

/* F16: the wake-up while the device is not in a network must not do
 * anything */
static void vTestF16_WakeUpWithoutNetwork(void)
{
    char szDetail[200];
    printf("F16 the wake-up without a network\n");
    vResetModel();
    vSetJoined(FALSE);
    vBoot();

    g_Flow.bTimerWakeUp = TRUE;
    APP_vSendWakeUpEvent();
    vMainLoopOnce();

    snprintf(szDetail, sizeof(szDetail), "keepalives=%d polling=%d steering=%d",
             g_Counts.iKeepAlives, g_Counts.iPollingStarts, g_Counts.iSteeringRequests);
    vCheck("F16a", g_Counts.iKeepAlives == 0 && g_Counts.iPollingStarts == 0 &&
                   g_Counts.iSteeringRequests == 0,
           szDetail);
}

/* ------------------------------------------------------------------ main */

int main(void)
{
    printf("=== JN5169 reset/join flow, real app code against a scripted stack ===\n\n");

    vTestF1_ResetJoined();
    vTestF2_SettingsSurvive();
    vTestF3_PreventReset();
    vTestF4_ResetWithoutNetwork();
    vTestF5_NoRingAfterFailedJoin();
    vTestF6_JoinSucceeds();
    vTestF7_LeaveFails();
    vTestF8_PdmFull();
    vTestF9_RemovedByCoordinator();
    vTestF10_RejoinFailure();
    vTestF11_ButtonEventsNeedNetwork();
    vTestF12_NoRingAcrossReboots();
    vTestF13_DeferredSteeringAfterReboot();
    vTestF14_TclkFailure();
    vTestF15_SteeringRejected();
    vTestF16_WakeUpWithoutNetwork();

    printf("\n%d check(s), %d failure(s)\n", g_iChecks, g_iFailures);
    return (g_iFailures == 0) ? 0 : 1;
}
