#include <jendefs.h>

#include "dbg.h"
#include "bdb_api.h"
#include "zcl.h"
#include "zcl_customcommand.h"
#include "AppHardwareApi.h"
#include "OnOff.h"
#include "MultistateInputBasic.h"

#include "app_battery.h"
#include "app_button_actions.h"
#include "app_events.h"
#include "app_led.h"
#include "app_main.h"
#include "app_node.h"
#include "app_polling.h"
#include "app_resources.h"
#include "device_config.h"
#include "ConfigurationCluster.h"

PRIVATE bool_t sendAppEvent(APP_tsEvent *sEvent);
PRIVATE void handleButtonEvent(APP_tsEvent *sAppEvent);
PRIVATE void handleResetDeviceEvent(void);
PRIVATE teZCL_Status eSendCommand(uint8 u8Endpoint, teCLD_OnOff_Command eOnOffCommand);
PRIVATE teZCL_Status eReportAction(uint8 u8Endpoint, teButtonAction eButtonAction);

// Set when a reset event did not fit into the event queue. The queue holds
// APP_QUEUE_SIZE events; the request of the user must not be lost, so it is
// kept here and handled in the next round of the event processing.
PRIVATE volatile bool_t bResetEventPending = FALSE;

PUBLIC void APP_vSendWakeUpEvent(void)
{
    APP_tsEvent sWakeUpEvent;
    sWakeUpEvent.eType = APP_WAKE_UP_EVENT;
    if (sendAppEvent(&sWakeUpEvent) == FALSE)
    {
        DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: The event queue is full, the wake up event is lost\n");
    }
}

PUBLIC void APP_vSendResetDeviceEvent(void)
{
    APP_tsEvent sResetDeviceEvent;
    sResetDeviceEvent.eType = APP_RESET_DEVICE_EVENT;
    if (sendAppEvent(&sResetDeviceEvent) == FALSE)
    {
        // The queue is full and the event is dropped by the queue. The
        // request of the user must not be lost: it is kept here and handled
        // in the next round of the event processing.
        DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: The event queue is full, the reset is kept pending\n");
        bResetEventPending = TRUE;
    }
}

PUBLIC void APP_vSendJoinEvent(void)
{
    APP_tsEvent sJoinEvent;
    sJoinEvent.eType = APP_JOIN_EVENT;
    if (sendAppEvent(&sJoinEvent) == FALSE)
    {
        DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: The event queue is full, the join event is lost\n");
    }
}

PUBLIC void APP_vSendButtonEvent(uint8 u8Endpoint, teButtonAction eButtonAction)
{
    APP_tsEvent sButtonEvent;
    sButtonEvent.eType = APP_BUTTON_EVENT;
    sButtonEvent.uEvent.sButton.u8Endpoint = u8Endpoint;
    sButtonEvent.uEvent.sButton.eButtonAction = eButtonAction;
    if (sendAppEvent(&sButtonEvent) == FALSE)
    {
        DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: The event queue is full, the button event is lost\n");
    }
}

PUBLIC void APP_vSendManualReportEvent(void)
{
    APP_tsEvent sManualReportEvent;
    sManualReportEvent.eType = APP_MANUAL_REPORT_EVENT;
    if (sendAppEvent(&sManualReportEvent) == FALSE)
    {
        DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: The event queue is full, the manual report event is lost\n");
    }
}

PUBLIC void APP_vProcessEvents(void)
{
    APP_tsEvent sAppEvent;
    sAppEvent.eType = APP_NO_EVENT;
    while (ZQ_bQueueReceive(&APP_msgAppEvents, &sAppEvent) == TRUE)
    {
        DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Found event %d in AppEvents queue\n", sAppEvent.eType);
        switch (sAppEvent.eType)
        {
        case APP_WAKE_UP_EVENT:
        {
            // The wake-up source is consumed here, unconditionally, and not
            // only in the "node joined" branch: a flag left over from a wake
            // that happened while the device was not on the network would
            // otherwise be taken for the source of the NEXT wake-up.
            bool_t bTimerWakeUp = APP_bConsumeTimerWakeUp();

            // The device woke up. A leave that was requested before this
            // wake-up was never confirmed - the confirmation arrives within
            // the wake-up cycle, while the radio is on. The leave is given
            // up then, so that a lost leave does not keep the side button
            // dead until the next power cycle.
            APP_vNotifyWakeUp();

            if (bNodeJoined())
            {
                DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Sending ZIGBEE keep alive\n");
                ZPS_eAplAfSendKeepAlive();
                DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Starting ZCL tick timer\n");
                ZTIMER_eStart(u8TimerZclTick, ZCL_TICK_TIME_MSEC);
                DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Starting polling in POLL_REGULAR mode\n");
                APP_vStartPolling(POLL_REGULAR);
                if (bTimerWakeUp)
                {
                    // Periodic wake-up. The battery is measured and published
                    // on every timer wake-up, i.e. every 4 hours with the
                    // 4 hour wake-up interval. The measurement happens inside
                    // the reporting call, so the reported value is always the
                    // fresh one.
                    APP_vOnTimerWakeUp();
                }
                else
                {
                    // Button wake-up: the button press itself publishes the
                    // battery (see the APP_BUTTON_EVENT case below). Nothing
                    // to do here - the device woke up to handle the button.
                    DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Button wake-up\n");
                }
            }
            else
            {
                DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Node is not joined. Doing nothing\n");
            }
            break;
        }

        case APP_RESET_DEVICE_EVENT:
            handleResetDeviceEvent();
            break;

        case APP_JOIN_EVENT:
        {
            // The search for a new network is started here, from the event
            // queue, and not from the BDB callback that requested it.
            DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Join requested. Resetting network records before NWK Steering...\n");
            APP_vResetNetworkRecordsAndRequestJoin();
            if (sDeviceConfig.sResetButtonConfig.bHasLed) {
                APP_vBlinkLed(sDeviceConfig.sResetButtonConfig.u32LedMask, 5);
            }
            BDB_eNsStartNwkSteering();
            break;
        }

        case APP_BUTTON_EVENT:
            if (bNodeJoined())
            {
                // The battery goes on the air BEFORE the action frame.
                //
                // The value is the one measured in the quiet window of this
                // wake-up (see APP_vCaptureBattery() in the wake up callback),
                // so no second ADC run is needed here. Publishing it first
                // means the coordinator sees the battery update before the
                // action.
                //
                // The release actions are skipped, so one press gesture
                // produces exactly one battery report: a momentary press
                // (PRESSED + RELEASED) and a long press (LONG_PRESSED +
                // LONG_RELEASED) each publish once.
                if ((sAppEvent.uEvent.sButton.eButtonAction != BUTTON_MOMENTARY_RELEASED_ACTION) &&
                    (sAppEvent.uEvent.sButton.eButtonAction != BUTTON_LONG_RELEASED_ACTION))
                {
                    APP_vOnButtonPress();
                }

                handleButtonEvent(&sAppEvent);
            }
            break;

        case APP_MANUAL_REPORT_EVENT:
            if (bNodeJoined())
            {
                // A short press of the side button: the device publishes its
                // battery so that it becomes visible again. The network is
                // not touched - the short press resets nothing.
                DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Manual report requested\n");
                APP_vOnManualReport();
            }
            else
            {
                DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Node is not joined. Doing nothing\n");
            }
            break;

        default:
            DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Unsupported event %d\n", sAppEvent.eType);
            break;
        }
    }

    // A reset event that did not fit into the queue is handled here, after
    // the queue has been emptied. The request of the user must not be lost:
    // the queue holds APP_QUEUE_SIZE events and a burst of wake up events can
    // fill it up.
    if (bResetEventPending)
    {
        bResetEventPending = FALSE;
        DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Handling the pending reset event\n");
        handleResetDeviceEvent();
    }
}

// The reset of the network on the user's request. The device leaves the
// network and joins a new one after the reboot.
PRIVATE void handleResetDeviceEvent(void)
{
    if ((eGetNodeState() == E_NO_NETWORK) || (eGetNodeState() == E_JOIN_REQUESTED))
    {
        // The device is not on a network: (re)start the search for one.
        // The request is kept in the node state, so that the search is
        // repeated after the next power cycle if it does not succeed.
        DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Device is not in network. Resetting network records before NWK Steering...\n");
        APP_vResetNetworkRecordsAndRequestJoin();
        if (sDeviceConfig.sResetButtonConfig.bHasLed) {
            APP_vBlinkLed(sDeviceConfig.sResetButtonConfig.u32LedMask, 5);
        }
        BDB_eNsStartNwkSteering();
        return;
    }

    // The device is on a network or on its way back to it.
    {
        tsZCL_ClusterInstance *psZCL_ClusterInstance;
        teZCL_Status eStatus = eZCL_SearchForClusterEntry(sDeviceConfig.u8BasicEndpoint, GENERAL_CLUSTER_ID_CONFIGURATION, TRUE, &psZCL_ClusterInstance);
        DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Search for cluster entry %d in endpoint %d status: %d\n", GENERAL_CLUSTER_ID_CONFIGURATION, sDeviceConfig.u8BasicEndpoint, eStatus);

        bool_t bPreventReset = ((tsCLD_Configuration *)psZCL_ClusterInstance->pvEndPointSharedStructPtr)->bPreventReset;
        // The protection covers the device on the network and the device that
        // is joining it again: bNodeJoined() is only true in E_JOINED, so
        // checking it alone would let the leave out while the device is
        // joining the network it is already on.
        if (((eGetNodeState() == E_JOINED) || (eGetNodeState() == E_JOINING)) && bPreventReset)
        {
            DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Reset prevention enabled. Doing nothing...\n");
            return;
        }

        // The stack takes one leave at a time. A second request would be
        // refused, and the refusal would be read as a failed leave: the
        // device would reset its network records and reboot right away,
        // before the confirmation of the first leave arrives.
        if (APP_bLeaveRequestAllowed() == FALSE)
        {
            DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: A leave is already on its way to the coordinator. Doing nothing...\n");
            return;
        }

        // The leave is confirmed asynchronously: the confirmation
        // handler resets the network records and asks for a new join.
        if (ZPS_eAplZdoLeaveNetwork(0UL, FALSE, FALSE) != ZPS_E_SUCCESS)
        {
            // The stack refused the request. Two cases:
            // - a leave of the application is still on its way, so the
            //   stack is busy leaving: the refusal says nothing about the
            //   fate of that leave, and its confirmation still comes. The
            //   network records must not be wiped now.
            // - no leave is on its way: the request itself failed, so the
            //   device has to reset the network records itself.
            if (APP_bLeaveOutstanding())
            {
                DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: The stack is busy leaving. Waiting for the confirmation...\n");
                // The request never went out, so no new leave is on its
                // way - but the previous one still is.
                APP_vNotifyLeaveRequestRefused();
                return;
            }
            DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Leave network msg failed. Force resetting device...\n");
            // The request never went out, so no leave is on its way.
            APP_vNotifyLeaveCompleted();
            APP_vResetNetworkRecordsAndRequestJoin();
            vAHI_SwReset();
            return;
        }

        // The request went out. From now on a leave of the application is
        // on its way: it is not confirmed yet, and a second request would
        // be refused by the stack.
        APP_vNotifyLeaveRequested();
    }
}

PRIVATE bool_t sendAppEvent(APP_tsEvent *sEvent)
{
    DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Sending event with type %d to AppEvents queue\n", sEvent->eType);
    return ZQ_bQueueSend(&APP_msgAppEvents, sEvent);
}

PRIVATE void handleButtonEvent(APP_tsEvent *sAppEvent)
{
    DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Got button event %d for endpoint %d\n", sAppEvent->uEvent.sButton.eButtonAction, sAppEvent->uEvent.sButton.u8Endpoint);
    switch (sAppEvent->uEvent.sButton.eButtonAction)
    {
    case BUTTON_TOGGLE_ACTION:
        eSendCommand(sAppEvent->uEvent.sButton.u8Endpoint, E_CLD_ONOFF_CMD_TOGGLE);
        eReportAction(sAppEvent->uEvent.sButton.u8Endpoint, BUTTON_TOGGLE_ACTION);
        break;

    case BUTTON_MOMENTRAY_PRESSED_ACTION:
        eSendCommand(sAppEvent->uEvent.sButton.u8Endpoint, E_CLD_ONOFF_CMD_ON);
        eReportAction(sAppEvent->uEvent.sButton.u8Endpoint, BUTTON_MOMENTRAY_PRESSED_ACTION);
        break;

    case BUTTON_MOMENTARY_RELEASED_ACTION:
        eSendCommand(sAppEvent->uEvent.sButton.u8Endpoint, E_CLD_ONOFF_CMD_OFF);
        eReportAction(sAppEvent->uEvent.sButton.u8Endpoint, BUTTON_MOMENTARY_RELEASED_ACTION);
        break;

    case BUTTON_SINGLE_CLICK_ACTION:
    case BUTTON_DOUBLE_CLICK_ACTION:
    case BUTTON_TRIPLE_CLICK_ACTION:
    case BUTTON_LONG_PRESSED_ACTION:
    case BUTTON_LONG_RELEASED_ACTION:
        eReportAction(sAppEvent->uEvent.sButton.u8Endpoint, sAppEvent->uEvent.sButton.eButtonAction);
        break;

    default:
        break;
    }
}

PRIVATE teZCL_Status eSendCommand(uint8 u8Endpoint, teCLD_OnOff_Command eOnOffCommand)
{
    tsZCL_Address addr;
    addr.uAddress.u16DestinationAddress = 0x0000;
    addr.eAddressMode = E_ZCL_AM_BOUND_NO_ACK;
    DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Sending On/Off command status...\n");
    uint8 sequenceNo;
    teZCL_Status eStatus = eCLD_OnOffCommandSend(
        u8Endpoint,
        1,
        &addr,
        &sequenceNo,
        eOnOffCommand);
    DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Sending On/Off command status: %02x\n", eStatus);
    return eStatus;
}

PRIVATE teZCL_Status eReportAction(uint8 u8Endpoint, teButtonAction eButtonAction)
{
    teZCL_Status eStatus;
    tsZCL_ClusterInstance *psZCL_ClusterInstance;
    eStatus = eZCL_SearchForClusterEntry(u8Endpoint, GENERAL_CLUSTER_ID_MULTISTATE_INPUT_BASIC, TRUE, &psZCL_ClusterInstance);
    DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Search for cluster entry %d in endpoint %d status: %d\n", GENERAL_CLUSTER_ID_MULTISTATE_INPUT_BASIC, u8Endpoint, eStatus);

    ((tsCLD_MultistateInputBasic *)psZCL_ClusterInstance->pvEndPointSharedStructPtr)->u16PresentValue = (zuint16)eButtonAction;
    DBG_vPrintf(
        TRACE_EVENTS,
        "APP EVENTS: Reporting multistate action EP=%d value=%d...\n",
        u8Endpoint,
        ((tsCLD_MultistateInputBasic *)psZCL_ClusterInstance->pvEndPointSharedStructPtr)->u16PresentValue);

    tsZCL_Address addr;
    addr.uAddress.u16DestinationAddress = 0x0000;
    addr.eAddressMode = E_ZCL_AM_SHORT_NO_ACK;
    PDUM_thAPduInstance myPDUM_thAPduInstance = hZCL_AllocateAPduInstance();
    eStatus = eZCL_ReportAttribute(
        &addr,
        GENERAL_CLUSTER_ID_MULTISTATE_INPUT_BASIC,
        E_CLD_MULTISTATE_INPUT_BASIC_ATTR_ID_PRESENT_VALUE,
        u8Endpoint,
        1,
        myPDUM_thAPduInstance);
    PDUM_eAPduFreeAPduInstance(myPDUM_thAPduInstance);
    DBG_vPrintf(TRACE_EVENTS, "APP EVENTS: Sending report status: %02x\n", eStatus);
    return eStatus;
}
