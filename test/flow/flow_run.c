/*
 * flow_scenarios.c - drives the real application code through the
 * reset/join flow and reports what the application did.
 *
 * The application sources are the real production sources, linked against
 * the real ZCL and the real BDB. Only the Zigbee stack, the PDM and the
 * hardware are modelled (flow_model.c), so every state transition below is
 * the one the firmware would really make.
 *
 * One process is one life of the device. The process ends when the
 * application asks for a software reset, exactly as the chip restarts on
 * the target. The PDM lives in a file, so the next process starts with the
 * same records the device would have in its EEPROM, and with the static
 * variables cleared, again like a real power cycle.
 *
 * The steps are given on the command line:
 *
 *   boot              the boot sequence, up to the BDB init success
 *   reset             the side button was held long enough
 *   wake              the device woke up
 *   join              the application asked for a new network
 *   leave-confirm     the stack confirmed the leave
 *   leave-indication  the coordinator removed the device
 *   steer-success     the steering found a network
 *   no-network        the steering found nothing
 *   join-failure      the network rejected the join
 *   overflow <n>      n reset events are pushed into the app queue
 *   state             print the state
 *
 * Usage: flow_scenarios <pdm file> <step> [step...]
 */

#include <jendefs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bdb_api.h"
#include "bdb_ns.h"
#include "app_buttons.h"
#include "zcl.h"
#include "zps_gen.h"

/* Implemented by the BDB state machine (bdb_state_machine.c), called here the
 * way the stack calls it. */
void APP_vGenCallback(uint8 u8Endpoint, ZPS_tsAfEvent *psStackEvent);
#include "zps_apl_af.h"
#include "zps_apl_zdo.h"
#include "ZQueue.h"
#include "ZTimer.h"

#include "app_events.h"
#include "app_init.h"
#include "app_node.h"
#include "app_resources.h"
#include "device_config.h"

#include "flow_model.h"

/* The wake-up callback of app_main.c. The callback itself is static, but
 * the descriptor that holds it is not, and the descriptor is what the
 * power manager calls. The quiet window of the wake-up - the battery
 * measurement - happens in this callback. */
#include "pwrm.h"

extern pwrm_tsCallbackDescriptor pwrm_Wakeup_desc;

/* The application registers its power manager callbacks in the cold start
 * (AppColdStart in the startup code). The host build does not run the
 * startup code, so the driver does it here. */
void vAppRegisterPWRMCallbacks(void);

/* The interrupt handler of the system controller: on the device it is the
 * way the wake timer of the hardware reaches the firmware. */
void vISR_SystemController(void);

/* The number of activities that keep the device awake. */
uint16 Flow_u16GetActivityCount(void);

static const char *pcszStateName(uint8 u8State)
{
    /* The order of the enum teNodeState of app_node.h. */
    switch (u8State)
    {
    case 0: return "E_NO_NETWORK";
    case 1: return "E_JOINED";
    case 2: return "E_JOINING";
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
    Flow_vLeaveConfirmed();
    memset(&sEvent, 0, sizeof(sEvent));
    sEvent.eEventType = BDB_EVENT_ZPSAF;
    sEvent.uEventData.sZpsAfEvent.u8EndPoint = sDeviceConfig.u8ZdoEndpoint;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.eType = ZPS_EVENT_NWK_LEAVE_CONFIRM;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.uEvent.sNwkLeaveConfirmEvent.eStatus = u8Status;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.uEvent.sNwkLeaveConfirmEvent.u64ExtAddr = u64ExtAddr;
    APP_vBdbCallback(&sEvent);
}

/* The APS data confirmation of a battery report, as the stack delivers it.
 * The status is 0 when the coordinator acknowledged the frame. */
static void vDeliverApsConfirm(uint8 u8Status)
{
    BDB_tsBdbEvent sEvent;
    memset(&sEvent, 0, sizeof(sEvent));
    sEvent.eEventType = BDB_EVENT_ZPSAF;
    sEvent.uEventData.sZpsAfEvent.u8EndPoint = sDeviceConfig.u8ZdoEndpoint;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.eType = ZPS_EVENT_APS_DATA_CONFIRM;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.uEvent.sApsDataConfirmEvent.u8Status = u8Status;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.uEvent.sApsDataConfirmEvent.uDstAddr.u16Addr = 0x0000;
    sEvent.uEventData.sZpsAfEvent.sStackEvent.uEvent.sApsDataConfirmEvent.u8DstEndpoint = 1;
    APP_vBdbCallback(&sEvent);
}

/* The discovery result, as the stack delivers it. This goes through the
 * real BDB state machine: the BDB decides whether it tries to join and how
 * many times it retries. */
static void vDeliverDiscoveryComplete(uint8 u8Status)
{
    BDB_tsZpsAfEvent sEvent;
    memset(&sEvent, 0, sizeof(sEvent));
    sEvent.u8EndPoint = sDeviceConfig.u8ZdoEndpoint;
    sEvent.sStackEvent.eType = ZPS_EVENT_NWK_DISCOVERY_COMPLETE;
    sEvent.sStackEvent.uEvent.sNwkDiscoveryEvent.eStatus = u8Status;
    sEvent.sStackEvent.uEvent.sNwkDiscoveryEvent.u8NetworkCount = g_Flow.u8NumNetworks;
    sEvent.sStackEvent.uEvent.sNwkDiscoveryEvent.psNwkDescriptors = NULL;
    /* Into the BDB queue, the way the stack does it. */
    APP_vGenCallback(sDeviceConfig.u8ZdoEndpoint, &sEvent.sStackEvent);
    bdb_taskBDB();
}

/* The result of a join attempt, as the stack delivers it. */
static void vDeliverJoinFailed(void)
{
    BDB_tsZpsAfEvent sEvent;
    memset(&sEvent, 0, sizeof(sEvent));
    sEvent.u8EndPoint = sDeviceConfig.u8ZdoEndpoint;
    sEvent.sStackEvent.eType = ZPS_EVENT_NWK_FAILED_TO_JOIN;
    sEvent.sStackEvent.uEvent.sNwkJoinFailedEvent.u8Status = 1;
    sEvent.sStackEvent.uEvent.sNwkJoinFailedEvent.bRejoin = FALSE;
    APP_vGenCallback(sDeviceConfig.u8ZdoEndpoint, &sEvent.sStackEvent);
    bdb_taskBDB();
}

/* The leave confirmation, delivered the way the stack delivers it: through
 * the BDB queue, so that the BDB state machine sees it. */
static void vDeliverLeaveConfirmToBdb(uint64 u64ExtAddr, uint8 u8Status)
{
    ZPS_tsAfEvent sStackEvent;
    Flow_vLeaveConfirmed();
    memset(&sStackEvent, 0, sizeof(sStackEvent));
    sStackEvent.eType = ZPS_EVENT_NWK_LEAVE_CONFIRM;
    sStackEvent.uEvent.sNwkLeaveConfirmEvent.eStatus = u8Status;
    sStackEvent.uEvent.sNwkLeaveConfirmEvent.u64ExtAddr = u64ExtAddr;
    APP_vGenCallback(sDeviceConfig.u8ZdoEndpoint, &sStackEvent);
    bdb_taskBDB();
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
/* Reporting                                                           */
/* ------------------------------------------------------------------ */

static void vPrintState(const char *pcszStep)
{
    printf("  %-18s state=%-16s pdm=%-16s leave=%u rejoin=%u reset=%u ka=%u poll=%u"
           " cfg(mode=%u prevent=%u) cfgDel=%u saves=%u q=%u mismatch=%u fmt=%08x"
           " bdb(net=%u comm=%u cstat=%u) scan=%u join=%u jfail=%u ns=%u tc=%llx sched=%u chans=",
           /* The channels the radio was on for. This is the energy cost of
            * the pass. */
           pcszStep,
           pcszStateName(eGetNodeState()),
           pcszStateName(Flow_u8GetPdmNodeStateValue()),
           g_Flow.u32LeaveRequests,
           g_Flow.u32RejoinRequests,
           g_Flow.u32SwResets,
           g_Flow.u32KeepAlives,
           g_Flow.u32Polls,
           Flow_u8GetPdmConfigMode(),
           Flow_u8GetPdmConfigPreventReset(),
           g_Flow.u32ConfigResets,
           g_Flow.u32NodeStateSaves,
           APP_msgAppEvents.u32MessageWaiting,
           APP_bPdmFormatMismatch(),
           Flow_u32GetPdmFormat(),
           sBDB.sAttrib.bbdbNodeIsOnANetwork,
           sBDB.sAttrib.u8bdbCommissioningMode,
           sBDB.sAttrib.ebdbCommissioningStatus,
           g_Flow.u32Scans,
           g_Flow.u32JoinAttempts,
           g_Flow.u32JoinFailures,
           (unsigned)eNS_State,
           (unsigned long long)zps_psAplAibGetAib(NULL)->u64ApsTrustCenterAddress,
           g_Flow.u32ScheduledTicks);
    {
        /* The channels the radio was on for. This is the energy cost of the
         * pass, one entry per channel the stack scanned. */
        uint32 u32Idx;
        for (u32Idx = 0; u32Idx < g_Flow.u32ScanCount; u32Idx++)
        {
            printf("%s%u", (u32Idx == 0) ? "" : ",", g_Flow.u32ScannedChannels[u32Idx]);
        }
    }
    printf("\n");
    /* The frames the device put on the air, in the order it sent them. The
     * order is what matters: the battery has to reach the coordinator
     * before the action of the button. */
    {
        uint32 u32Idx;
        for (u32Idx = 0; u32Idx < g_Flow.u32ApsFrames; u32Idx++)
        {
            const tsFlowApsFrame *psFrame = &g_Flow.sApsFrames[u32Idx];
            printf("    aps[%u] cluster=0x%04x dst=%u src=%u mode=%u len=%u"
                   " adcsamples=%u radio=%u payload=",
                   u32Idx, psFrame->u16ClusterId, psFrame->u8DstEndpoint,
                   psFrame->u8SrcEndpoint, psFrame->u8Mode, psFrame->u16PayloadSize,
                   psFrame->u32AdcSamples, psFrame->bRadioOn);
            for (uint8 u8B = 0; u8B < psFrame->u16PayloadSize; u8B++)
            {
                printf("%02x", psFrame->au8Payload[u8B]);
            }
            printf("\n");
        }
    }
    printf("    activity=%u\n", (unsigned)Flow_u16GetActivityCount());
    printf("    adc enables=%u samples=%u reads=%u value=%u\n",
           g_Flow.u32AdcEnables, g_Flow.u32AdcSamples, g_Flow.u32AdcReads,
           g_Flow.u16AdcValue);
    fflush(stdout);
}

/* ------------------------------------------------------------------ */
/* The steps                                                           */
/* ------------------------------------------------------------------ */

static void vStepBoot(void)
{
    /* The real order comes from app_main.c: the resources (the timers and
     * the queues) are set up first, then the application is initialised,
     * then the BDB is started. BDB_vStart() delivers INIT_SUCCESS to the
     * application by itself, exactly as on the device. */
    APP_vInitResources();
    APP_vInitialise(NULL);
    BDB_vStart();
    APP_vProcessEvents();
}

static void vStepReset(void)
{
    APP_vSendResetDeviceEvent();
    APP_vProcessEvents();
}

static void vStepWake(void)
{
    APP_vSendWakeUpEvent();
    APP_vProcessEvents();
}

static void vStepJoin(void)
{
    APP_vSendJoinEvent();
    APP_vProcessEvents();
}

/* The final state, printed when the process ends. The firmware can ask for
 * a reset in the middle of a step, and then the state of that step is never
 * printed by the loop below - this is what the test reads instead. */
static void vPrintFinalState(void)
{
    vPrintState("final");
}

int main(int argc, char **argv)
{
    int i;

    if (argc < 3)
    {
        printf("usage: %s <pdm file> <step> [step...]\n", argv[0]);
        return 1;
    }

    atexit(vPrintFinalState);
    Flow_vSetPdmFile(argv[1]);

    /* The ADC of the board. The model returns this reading. */
    g_Flow.u16AdcValue = 3000;

    /* The wake-up callback of the application is registered in the cold
     * start on the device. */
    vAppRegisterPWRMCallbacks();

    for (i = 2; i < argc; i++)
    {
        const char *pcszStep = argv[i];

        if (strcmp(pcszStep, "boot") == 0)
        {
            vStepBoot();
        }
        else if (strcmp(pcszStep, "reset") == 0)
        {
            vStepReset();
        }
        else if (strcmp(pcszStep, "wake") == 0)
        {
            vStepWake();
        }
        else if (strcmp(pcszStep, "timer-expired") == 0)
        {
            /* The hardware wake-up timer fires. On the device the interrupt
             * of the system controller reads the status register and calls
             * APP_vOnWakeTimer1(), which asks the power manager to run the
             * wake-up callbacks. The host does the same, through the real
             * interrupt handler of the firmware. */
            g_Flow.u8WakeTimerStatus = E_AHI_WAKE_TIMER_MASK_1;
            vISR_SystemController();
            g_Flow.u8WakeTimerStatus = 0;
        }
        else if (strcmp(pcszStep, "main-loop") == 0)
        {
            /* One turn of the main loop of the firmware: the tasks run, the
             * application processes its events and then it tries to go to
             * sleep. The sleep attempt is what schedules the wake-up timer
             * for the next periodic wake-up. */
            zps_taskZPS();
            bdb_taskBDB();
            ZTIMER_vTask();
            APP_vProcessEvents();
            vAHI_WatchdogRestart();
            Flow_vAttemptToSleep();
            PWRM_vManagePower();
        }
        else if (strcmp(pcszStep, "events") == 0)
        {
            /* The application processes its event queue: the wake-up event
             * is handled here, and that is where the keep alive, the poll
             * and the battery report happen. */
            APP_vProcessEvents();
        }
        else if (strcmp(pcszStep, "wakeup-callback") == 0)
        {
            /* The real PWRM wake-up callback: it measures the battery in
             * the quiet window, before the radio is restored. */
            pwrm_Wakeup_desc.prCallback();
        }
        else if (strcmp(pcszStep, "join") == 0)
        {
            vStepJoin();
        }
        else if (strcmp(pcszStep, "leave-confirm") == 0)
        {
            vDeliverLeaveConfirm(0, 0);
        }
        else if (strcmp(pcszStep, "aps-confirm-ok") == 0)
        {
            /* The coordinator acknowledged the battery report. */
            vDeliverApsConfirm(0);
        }
        else if (strcmp(pcszStep, "aps-confirm-fail") == 0)
        {
            /* The battery report was not acknowledged. */
            vDeliverApsConfirm(0xE9);
        }
        else if (strcmp(pcszStep, "leave-confirm-fail") == 0)
        {
            /* The stack answers with an error status. */
            vDeliverLeaveConfirm(0, 1);
        }
        else if (strcmp(pcszStep, "fill") == 0)
        {
            /* Fills the app event queue with the given number of events, so
             * that the next event does not fit into it any more. */
            int j;
            int u8Count = (i + 1 < argc) ? atoi(argv[i + 1]) : 10;
            for (j = 0; j < u8Count; j++)
            {
                APP_vSendWakeUpEvent();
            }
            i++;
        }
        else if (strcmp(pcszStep, "leave-indication") == 0)
        {
            vDeliverLeaveIndication(0, 0);
        }
        else if (strcmp(pcszStep, "discovery") == 0)
        {
            /* The scan on one channel finished. */
            vDeliverDiscoveryComplete(0 /* MAC_ENUM_SUCCESS */);
        }
        else if (strcmp(pcszStep, "scan-loop") == 0)
        {
            /* Delivers the given number of discovery results, one per
             * channel, the way the stack does it. The real BDB state machine
             * decides when it is done: it stops when the channel sets are
             * exhausted and reports NO_NETWORK. */
            int j;
            int iCount = atoi(argv[i + 1]);
            i++;
            for (j = 0; j < iCount; j++)
            {
                vDeliverDiscoveryComplete(0 /* MAC_ENUM_SUCCESS */);
            }
        }
        else if (strcmp(pcszStep, "discovery-fail") == 0)
        {
            /* The scan on one channel failed. */
            vDeliverDiscoveryComplete(1);
        }
        else if (strcmp(pcszStep, "trust-centre") == 0)
        {
            /* The network has a trust centre, so the TCLK exchange runs
             * after the join. */
            zps_psAplAibGetAib(NULL)->u64ApsTrustCenterAddress = 0x0102030405060708ULL;
        }
        else if (strcmp(pcszStep, "no-trust-centre") == 0)
        {
            /* No trust centre: the TCLK exchange is skipped. */
            zps_psAplAibGetAib(NULL)->u64ApsTrustCenterAddress = 0xFFFFFFFFFFFFFFFFULL;
        }
        else if (strcmp(pcszStep, "hold-side-release") == 0)
        {
            /* The button is released. The scanner needs the release before
             * it accepts the next press. */
            uint32 u32Ticks = (uint32)atoi(argv[i + 1]);
            uint32 u32Tick;
            i++;
            g_FlowDioInput |= (1UL << 0);
            for (u32Tick = 0; u32Tick < u32Ticks; u32Tick++)
            {
                APP_cbTimerButtonScan(NULL);
            }
            APP_vProcessEvents();
        }
        else if (strcmp(pcszStep, "node-desc") == 0)
        {
            /* The node descriptor response of the trust centre, and the
             * data indication that carries it. */
            ZPS_tsAfEvent sStackEvent;
            memset(&sStackEvent, 0, sizeof(sStackEvent));
            sStackEvent.eType = ZPS_EVENT_APS_DATA_INDICATION;
            sStackEvent.uEvent.sApsDataIndEvent.hAPduInst = NULL;
            Flow_vSetNodeDescResponse((uint8)atoi(argv[i + 1]), (uint8)atoi(argv[i + 2]));
            i += 2;
            APP_vGenCallback(0, &sStackEvent);
            bdb_taskBDB();
        }
        else if (strcmp(pcszStep, "tc-status") == 0)
        {
            /* The result of the trust centre link key exchange. This is the
             * step that decides whether the steering ends with a success or
             * with a leave and a join failure. */
            ZPS_tsAfEvent sStackEvent;
            /* The key descriptor the stack hands over with a successful
             * exchange. The BDB prints the link key from it, so it has to be
             * a real descriptor and not NULL. */
            static ZPS_tsAplApsKeyDescriptorEntry sKeyDesc;
            uint8 au8Key[16] = {0x5a};
            memset(&sStackEvent, 0, sizeof(sStackEvent));
            sStackEvent.eType = ZPS_EVENT_TC_STATUS;
            sStackEvent.uEvent.sApsTcEvent.u8Status = (strcmp(argv[i + 1], "fail") == 0) ? 1 : 0;
            memcpy(sKeyDesc.au8LinkKey, au8Key, sizeof(au8Key));
            sStackEvent.uEvent.sApsTcEvent.uTcData.pKeyDesc = &sKeyDesc;
            APP_vGenCallback(sDeviceConfig.u8ZdoEndpoint, &sStackEvent);
            bdb_taskBDB();
            i++;
        }
        else if (strcmp(pcszStep, "leave-confirm-bdb") == 0)
        {
            /* The leave confirmation, through the BDB queue. */
            vDeliverLeaveConfirmToBdb(0, 0);
        }
        else if (strcmp(pcszStep, "adc-sequence") == 0)
        {
            /* The readings the ADC returns, one per conversion. This is what
             * makes the median of the capture testable: one of the values can
             * be an outlier, and the published voltage has to ignore it.
             * The step takes every following argument up to the next step. */
            uint16 au16Values[FLOW_MAX_ADC_SEQUENCE];
            uint8 u8Count = 0;
            while (((i + 1) < argc) && (u8Count < FLOW_MAX_ADC_SEQUENCE))
            {
                char cNext = argv[i + 1][0];
                if ((cNext < '0') || (cNext > '9'))
                {
                    break;
                }
                au16Values[u8Count++] = (uint16)atoi(argv[i + 1]);
                i++;
            }
            Flow_vSetAdcSequence(au16Values, u8Count);
        }
        else if (strcmp(pcszStep, "tick") == 0)
        {
            /* Advances the timer by the given number of milliseconds. The
             * BDB runs on timers, so this is what lets the state machine
             * continue: the timer after a join, the scan timers and so on. */
            uint32 u32Ms = (uint32)atoi(argv[i + 1]);
            uint32 u32Count;
            i++;
            for (u32Count = 0; u32Count < u32Ms; u32Count++)
            {
                ISR_vTickTimer();
                ZTIMER_vTask();
            }
        }
        else if (strcmp(pcszStep, "joined") == 0)
        {
            /* The join succeeded: the stack reports the new address. */
            BDB_tsZpsAfEvent sEvent;
            memset(&sEvent, 0, sizeof(sEvent));
            sEvent.u8EndPoint = sDeviceConfig.u8ZdoEndpoint;
            sEvent.sStackEvent.eType = ZPS_EVENT_NWK_JOINED_AS_ENDDEVICE;
            sEvent.sStackEvent.uEvent.sNwkJoinedEvent.u16Addr = 0x1234;
            APP_vGenCallback(sDeviceConfig.u8ZdoEndpoint, &sEvent.sStackEvent);
            bdb_taskBDB();
        }
        else if (strcmp(pcszStep, "join-failed") == 0)
        {
            /* The join attempt was refused by the network. */
            vDeliverJoinFailed();
        }
        else if (strcmp(pcszStep, "scan-networks") == 0)
        {
            /* How many networks the scan finds and whether they accept
             * new devices. */
            uint8 u8Count = (uint8)atoi(argv[i + 1]);
            uint8 u8Permit = (uint8)atoi(argv[i + 2]);
            Flow_vSetScanNetworks(u8Count, u8Permit);
            i += 2;
        }
        else if (strcmp(pcszStep, "join-refusals") == 0)
        {
            /* How many join attempts the network refuses before it lets
             * the device in. */
            g_Flow.u32JoinRefusals = (uint32)atoi(argv[i + 1]);
            i++;
        }
        else if (strcmp(pcszStep, "hold-side") == 0)
        {
            /* The side button is held while the device boots. The scanner
             * is called once per 10 ms tick. */
            uint32 u32Ticks = (uint32)atoi(argv[i + 1]);
            uint32 u32Tick;
            i++;
            /* the button is active low */
            g_FlowDioInput &= ~(1UL << 0);
            for (u32Tick = 0; u32Tick < u32Ticks; u32Tick++)
            {
                APP_cbTimerButtonScan(NULL);
            }
            g_FlowDioInput |= (1UL << 0);
            APP_vProcessEvents();
        }
        else if (strcmp(pcszStep, "hold-main") == 0)
        {
            /* The main button is held while the device boots. */
            uint32 u32Ticks = (uint32)atoi(argv[i + 1]);
            uint32 u32Tick;
            i++;
            g_FlowDioInput &= ~(1UL << 16);
            for (u32Tick = 0; u32Tick < u32Ticks; u32Tick++)
            {
                APP_cbTimerButtonScan(NULL);
            }
            g_FlowDioInput |= (1UL << 16);
            APP_vProcessEvents();
        }
        else if (strcmp(pcszStep, "steer-again") == 0)
        {
            /* A second steering request while one is already running. */
            printf("  steering again -> %u\n", (unsigned)BDB_eNsStartNwkSteering());
        }
        else if (strcmp(pcszStep, "steer-success") == 0)
        {
            vDeliverBdbEvent(BDB_EVENT_NWK_STEERING_SUCCESS);
        }
        else if (strcmp(pcszStep, "rejoin-success") == 0)
        {
            vDeliverBdbEvent(BDB_EVENT_REJOIN_SUCCESS);
        }
        else if (strcmp(pcszStep, "rejoin-failure") == 0)
        {
            vDeliverBdbEvent(BDB_EVENT_REJOIN_FAILURE);
        }
        else if (strcmp(pcszStep, "no-network") == 0)
        {
            vDeliverBdbEvent(BDB_EVENT_NO_NETWORK);
        }
        else if (strcmp(pcszStep, "join-failure") == 0)
        {
            vDeliverBdbEvent(BDB_EVENT_NWK_JOIN_FAILURE);
        }
        else if (strcmp(pcszStep, "overflow") == 0)
        {
            int j;
            int u8Count = (i + 1 < argc) ? atoi(argv[i + 1]) : 15;
            for (j = 0; j < u8Count; j++)
            {
                APP_vSendResetDeviceEvent();
            }
            i++;
        }
        else if (strcmp(pcszStep, "seed") == 0)
        {
            /* The PDM contents the device has in its EEPROM. */
            Flow_vSetPdmNodeState(1, (uint8)atoi(argv[i + 1]));
            Flow_vSetPdmConfig(1, (uint8)atoi(argv[i + 2]), (uint8)atoi(argv[i + 3]));
            Flow_vSetPdmFormat(1, (uint32)strtoul(argv[i + 4], NULL, 0));
            i += 4;
        }
        else if (strcmp(pcszStep, "leave-mode") == 0)
        {
            /* ok | fail */
            if (strcmp(argv[i + 1], "fail") == 0)
            {
                g_Flow.eLeaveMode = FLOW_LEAVE_FAIL;
            }
            else if (strcmp(argv[i + 1], "many") == 0)
            {
                /* The stack takes every leave request, even while another
                 * one is on its way. */
                g_Flow.eLeaveMode = FLOW_LEAVE_MANY;
            }
            else
            {
                g_Flow.eLeaveMode = FLOW_LEAVE_OK;
            }
            i++;
        }
        else if (strcmp(pcszStep, "pdm-save-fails") == 0)
        {
            g_Flow.bPdmSaveFails = 1;
        }
        else if (strcmp(pcszStep, "pdm-read-fails") == 0)
        {
            g_Flow.bPdmReadFails = 1;
        }
        else if (strcmp(pcszStep, "state") == 0)
        {
            /* nothing to do, the state is printed after every step */
        }
        else
        {
            printf("unknown step: %s\n", pcszStep);
            return 1;
        }

        vPrintState(pcszStep);
    }

    return 0;
}
