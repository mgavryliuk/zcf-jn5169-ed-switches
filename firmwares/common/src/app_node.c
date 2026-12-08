#include <jendefs.h>

#include "dbg.h"
#include "bdb_api.h"
#include "zcl.h"
#include "zps_apl_af.h"
#include "zps_nwk_nib.h"
#include "zps_apl_zdo.h"
#include "AppHardwareApi.h"
#include "PDM.h"

#include "pdum_gen.h"

#include "device_config.h"
#include "ConfigurationCluster.h"
#include "app_basic_endpoint.h"
#include "app_battery.h"
#include "app_events.h"
#include "app_init.h"
#include "app_node.h"
#include "app_on_off_endpoint.h"
#include "app_polling.h"
#include "app_reporting.h"
#include "app_resources.h"

PRIVATE teNodeState eNodeState;

// Set when the application asked the stack to leave the network. The leave
// confirmation arrives asynchronously, so this flag tells the leave handler
// that the leave was the user's wish and not a removal by the coordinator.
PRIVATE bool_t bLeaveRequestedByUser = FALSE;

// The rejoin after a run of unacknowledged reports. The first attempts are
// automatic; when they fail too, the next one waits for the user to press the
// main button: the coordinator may simply be gone and a rejoin scans the
// channels, which costs the battery.
#define APP_MAX_AUTOMATIC_REJOINS 2
PRIVATE uint8 u8RejoinAttempts = 0;
PRIVATE bool_t bRejoinWaitsForPress = FALSE;

// Set while a leave request is on its way to the coordinator and no
// confirmation has arrived yet.
PRIVATE bool_t bLeaveOutstanding = FALSE;

// Set while no new leave request may be sent, because one is already on its
// way. The stack takes one leave at a time: a second request would be
// refused, and the application would read that refusal as a failed leave.
PRIVATE bool_t bLeaveRequestBlocked = FALSE;

PRIVATE void vInitialiseZCL(void);
PRIVATE void cbGeneralZCLCallback(tsZCL_CallBackEvent *psEvent);
PRIVATE void vInitialiseBDB(void);
PRIVATE void vConfigureLeavePolicy(void);
PRIVATE void vHandleNetworkJoinAndRejoin(void);
PRIVATE void vHandleNeworkJoinFailed(void);
PRIVATE void vHandleAFEvent(BDB_tsZpsAfEvent *psZpsAfEvent);
PRIVATE void vHandleZDOEvents(BDB_tsZpsAfEvent *psZpsAfEvent);
PRIVATE void vHandleTrustCentreStatus(BDB_tsZpsAfEvent *psZpsAfEvent);
PRIVATE void vResetNetworkRecords(teNodeState eState);

PUBLIC void APP_vInitialiseNode(void)
{
    uint16 u16ByteRead = 0;
    PDM_teStatus eStatus;
    eNodeState = E_NO_NETWORK;
    if (APP_bPdmFormatMismatch())
    {
        // The records were not written by this firmware: their content is not
        // trusted, so the device is treated as not being on a network.
        DBG_vPrintf(TRACE_NODE, "NODE: The PDM was not written by this firmware, the state is not trusted\n");
    }
    else
    {
        eStatus = PDM_eReadDataFromRecord(PDM_ID_APP_END_DEVICE, &eNodeState, sizeof(teNodeState), &u16ByteRead);
        if ((eStatus != PDM_E_STATUS_OK) || (u16ByteRead != sizeof(teNodeState)) || (eNodeState > E_JOIN_REQUESTED))
        {
            // No usable record in PDM: the device is not on a network.
            eNodeState = E_NO_NETWORK;
        }
    }
    DBG_vPrintf(TRACE_NODE, "NODE: Status - %d\n", eNodeState);
    vInitialiseZCL();
    vMakeSupportedAttributesReportable();
    ZPS_eAplAfInit();
    ZPS_bAplAfSetEndDeviceTimeout(ZED_TIMEOUT_8192_MIN);

    if (APP_bPdmFormatMismatch())
    {
        // The records were not written by this firmware: the network records
        // (the old network, the old keys and the old address) are reset, the
        // settings of the device are kept. This has to happen before the BDB
        // is initialised, so that the BDB does not see a node that is
        // "on a network".
        DBG_vPrintf(TRACE_NODE, "NODE: Resetting the network records of a foreign PDM\n");
        APP_vResetNetworkRecords();
    }

    vInitialiseBDB();
}

PUBLIC bool_t bNodeJoined(void)
{
    return eNodeState == E_JOINED;
}

PUBLIC teNodeState eGetNodeState(void)
{
    return eNodeState;
}

PUBLIC void APP_vBdbCallback(BDB_tsBdbEvent *psBdbEvent)
{
    switch (psBdbEvent->eEventType)
    {
    case BDB_EVENT_NONE:
        break;

    case BDB_EVENT_ZPSAF:
        vHandleAFEvent(&psBdbEvent->uEventData.sZpsAfEvent);
        break;

    case BDB_EVENT_INIT_SUCCESS:
        DBG_vPrintf(TRACE_NODE, "BDB CALLBACK: BDB_EVENT_INIT_SUCCESS\n");
        if (eGetNodeState() == E_JOIN_REQUESTED)
        {
            // The user asked for a network reset before the reboot: BDB is
            // initialised now, so the search for a new network can start.
            // The request is handled from the event queue, i.e. outside the
            // BDB callback.
            APP_vSendJoinEvent();
        }
        break;

    case BDB_EVENT_REJOIN_FAILURE:
        DBG_vPrintf(TRACE_NODE, "BDB CALLBACK: BDB_EVENT_REJOIN_FAILURE\n");
        if (u8RejoinAttempts >= APP_MAX_AUTOMATIC_REJOINS)
        {
            // The automatic attempts are used up: the next rejoin waits for
            // the user, so that a missing coordinator does not cost the
            // battery on every cycle.
            bRejoinWaitsForPress = TRUE;
        }
        vHandleNeworkJoinFailed();
        break;

    case BDB_EVENT_NWK_JOIN_FAILURE:
        DBG_vPrintf(TRACE_NODE, "BDB CALLBACK: BDB_EVENT_NWK_JOIN_FAILURE\n");
        // The network was left after a failed join: the search for a new
        // network is over. The request is dropped, so that the device does
        // not start the search again on every power cycle.
        vHandleNeworkJoinFailed();
        break;

    case BDB_EVENT_REJOIN_SUCCESS:
        DBG_vPrintf(TRACE_NODE, "BDB CALLBACK: BDB_EVENT_REJOIN_SUCCESS\n");
        u8RejoinAttempts = 0;
        bRejoinWaitsForPress = FALSE;
        vHandleNetworkJoinAndRejoin();
        APP_vStartPolling(POLL_FAST);
        break;

    case BDB_EVENT_NWK_STEERING_SUCCESS:
        DBG_vPrintf(TRACE_NODE, "BDB CALLBACK: BDB_EVENT_NWK_STEERING_SUCCESS\n");
        vHandleNetworkJoinAndRejoin();
        break;

    case BDB_EVENT_NO_NETWORK:
        DBG_vPrintf(TRACE_NODE, "BDB CALLBACK: BDB_EVENT_NO_NETWORK\n");
        vHandleNeworkJoinFailed();
        break;

    case BDB_EVENT_APP_START_POLLING:
        DBG_vPrintf(TRACE_NODE, "BDB CALLBACK: BDB_EVENT_APP_START_POLLING\n");
        APP_vStartPolling(POLL_COMMISSIONING);
        break;

    default:
        DBG_vPrintf(TRACE_NODE, "BDB CALLBACK: evt %d", psBdbEvent->eEventType);
        break;
    }
}

PUBLIC void APP_vResetNetworkRecords(void)
{
    vResetNetworkRecords(E_NO_NETWORK);
}

PUBLIC void APP_vResetNetworkRecordsAndRequestJoin(void)
{
    vResetNetworkRecords(E_JOIN_REQUESTED);
}

// Reset the network records and store the state that follows the reset.
// The button mode and the reset protection live in their own PDM record and
// are not touched here.
PRIVATE void vResetNetworkRecords(teNodeState eState)
{
    PDM_teStatus eStatus;
    ZPS_eAplAibSetApsUseExtendedPanId(0);
    ZPS_vDefaultStack();
    ZPS_vSetKeys();
    eNodeState = eState;
    eStatus = PDM_eSaveRecordData(PDM_ID_APP_END_DEVICE, &eNodeState, sizeof(teNodeState));
    if (eStatus != PDM_E_STATUS_OK)
    {
        DBG_vPrintf(TRACE_NODE, "NODE: Failed to save the node state (status %d)\n", eStatus);
    }
    ZPS_vSaveAllZpsRecords();
}

PUBLIC void APP_vNotifyLeaveRequested(void)
{
    bLeaveRequestedByUser = TRUE;
    bLeaveOutstanding = TRUE;
    bLeaveRequestBlocked = TRUE;
}

// The leave is over, whatever its result. A new leave request can be sent
// now.
PUBLIC void APP_vNotifyLeaveCompleted(void)
{
    bLeaveOutstanding = FALSE;
    bLeaveRequestBlocked = FALSE;
}

// The stack refused the request, so no leave of this request is on its way.
// A leave that is still running in the stack is kept: its confirmation will
// reset the network records, and it must not be wiped before that.
PUBLIC void APP_vNotifyLeaveRequestRefused(void)
{
    bLeaveRequestBlocked = FALSE;
}

// The device woke up. A leave that was requested before this wake-up was
// never confirmed: the confirmation of a leave arrives within the wake-up
// cycle, while the device is awake and the radio is on. The request is
// given up, so that the side button works again.
PUBLIC void APP_vNotifyWakeUp(void)
{
    if (bLeaveOutstanding)
    {
        DBG_vPrintf(TRACE_NODE, "NODE: The leave was not confirmed, a new one may be requested\n");
        bLeaveRequestBlocked = FALSE;
    }
}

// TRUE if a leave request may be sent now.
PUBLIC bool_t APP_bLeaveRequestAllowed(void)
{
    return (bLeaveRequestBlocked == FALSE);
}

// TRUE while a leave of the application is still on its way and not
// confirmed. The stack refuses a new leave request while it is leaving, and
// that refusal must not be read as a failed leave.
PUBLIC bool_t APP_bLeaveOutstanding(void)
{
    return bLeaveOutstanding;
}

// The rejoin after a run of unacknowledged reports.
PUBLIC void APP_vRequestRejoinAfterReportFailures(void)
{
    if (bRejoinWaitsForPress)
    {
        DBG_vPrintf(TRACE_NODE, "NODE: Rejoin waits for the main button\n");
        return;
    }
    u8RejoinAttempts++;
    DBG_vPrintf(TRACE_NODE, "NODE: Rejoin attempt %d\n", u8RejoinAttempts);
    (void)ZPS_eAplZdoRejoinNetwork(TRUE);
}

PUBLIC void APP_vRejoinOnButtonPress(void)
{
    if (!bRejoinWaitsForPress)
    {
        return;
    }
    DBG_vPrintf(TRACE_NODE, "NODE: Main button pressed, rejoining again\n");
    bRejoinWaitsForPress = FALSE;
    u8RejoinAttempts = 0;
    (void)ZPS_eAplZdoRejoinNetwork(TRUE);
}

PUBLIC void APP_vFactoryResetRecords(void)
{
    DBG_vPrintf(TRACE_NODE, "NODE: Factory Reset\n");
    APP_vResetNetworkRecords();
    vResetConfigurationCluster();
    DBG_vPrintf(TRACE_NODE, "NODE: Factory Reset - Finished. Reseting device...\n");
}


PRIVATE void vInitialiseZCL(void)
{
    teZCL_Status eZCL_Status;
    eZCL_Status = eZCL_Initialise(&cbGeneralZCLCallback, apduZCL);
    if (eZCL_Status != E_ZCL_SUCCESS)
    {
        DBG_vPrintf(TRACE_NODE, "NODE: eZLO_Initialise failed with status :%d\n", eZCL_Status);
    }

    APP_vRegisterBasicEndPoint();
    APP_vRegisterOnOffEndPoints();
    ZTIMER_eStart(u8TimerZclTick, ZCL_TICK_TIME_MSEC);
}

PRIVATE void cbGeneralZCLCallback(tsZCL_CallBackEvent *psEvent)
{
    DBG_vPrintf(TRACE_NODE, "NODE: cbGeneralZCLCallback event type: %d\n", psEvent->eEventType);
}

PRIVATE void vInitialiseBDB(void)
{

    DBG_vPrintf(TRACE_NODE, "NODE: vInitialiseBDB\n");
    BDB_tsInitArgs sInitArgs;
    if (bNodeJoined())
    {
        DBG_vPrintf(TRACE_NODE, "NODE: Device is in network. Changing status to E_JOINING...\n");
        eNodeState = E_JOINING;
        sBDB.sAttrib.bbdbNodeIsOnANetwork = TRUE;
    }
    sInitArgs.hBdbEventsMsgQ = &APP_msgBdbEvents;
    BDB_vInit(&sInitArgs);
    vConfigureLeavePolicy();
}

PRIVATE void vConfigureLeavePolicy(void)
{
    void *pvNwk = ZPS_pvAplZdoGetNwkHandle();
    ZPS_vNwkNibSetLeaveAllowed(pvNwk, TRUE);
    ZPS_vNwkNibSetLeaveRejoin(pvNwk, FALSE);
}


PRIVATE void vHandleNetworkJoinAndRejoin(void)
{
    vConfigureLeavePolicy();
    DBG_vPrintf(TRACE_NODE, "NODE: Device successfully joined network. Saving state to PDM\n");
    eNodeState = E_JOINED;
    PDM_eSaveRecordData(PDM_ID_APP_END_DEVICE, &eNodeState, sizeof(teNodeState));
    ZPS_vSaveAllZpsRecords();

    // The device is on the network now, so the coordinator can be reached.
    // This is the startup report: the battery is measured and published
    // right after the join/rejoin. If the frame does not make it out, the
    // report stays owed and is retried on the next wake-up.
    APP_vOnNetworkUp();
}

PRIVATE void vHandleNeworkJoinFailed(void)
{
    DBG_vPrintf(TRACE_NODE, "NODE: Device failed to join the network\n");
    if (eGetNodeState() == E_JOIN_REQUESTED)
    {
        // The search for a network, started on the user's request, has
        // failed. The request is dropped now, so that the device does not
        // start the search again on every wake-up or power cycle: the search
        // switches the radio on for every channel of both channel sets and
        // would drain the battery. The user starts the search again with
        // the side button.
        DBG_vPrintf(TRACE_NODE, "NODE: The join request is cleared, the device stays out of the network\n");
        eNodeState = E_NO_NETWORK;
        PDM_teStatus eStatus = PDM_eSaveRecordData(PDM_ID_APP_END_DEVICE, &eNodeState, sizeof(teNodeState));
        if (eStatus != PDM_E_STATUS_OK)
        {
            DBG_vPrintf(TRACE_NODE, "NODE: Failed to save the node state (status %d)\n", eStatus);
        }
    }
}


PRIVATE void vHandleTrustCentreStatus(BDB_tsZpsAfEvent *psZpsAfEvent)
{
    if (psZpsAfEvent->sStackEvent.uEvent.sApsTcEvent.u8Status == 0x00)
    {
        // The trust centre gave the key: the BDB finishes the join and
        // reports the success. Nothing to do here.
        return;
    }
    if (eGetNodeState() != E_JOIN_REQUESTED)
    {
        // The device is not searching for a network: there is no request to
        // drop.
        return;
    }
    // The trust centre refused the key. The BDB leaves the network now and
    // waits for the confirmation of the leave - and that confirmation can be
    // lost, for example when the coordinator disappears at that moment.
    // The BDB reports the failure only after the confirmation, so the
    // application cannot wait for it: the search is over now and the request
    // is dropped here. Otherwise the request would survive in the PDM and
    // the device would scan all the channels of both channel sets again on
    // every power cycle.
    DBG_vPrintf(TRACE_NODE, "NODE: The trust centre refused the key: the search is over\n");
    vHandleNeworkJoinFailed();
    // The BDB stays in the commissioning state until the confirmation of the
    // leave arrives, and it would refuse a new search until then. The status
    // is cleared here, so that the user can start the search again with the
    // side button: the state machine starts the new scan by itself.
    sBDB.sAttrib.ebdbCommissioningStatus = E_BDB_COMMISSIONING_STATUS_TCLK_EX_FAILURE;
    sBDB.sAttrib.bbdbNodeIsOnANetwork = FALSE;
}

PRIVATE void vHandleAFEvent(BDB_tsZpsAfEvent *psZpsAfEvent)
{
    if (psZpsAfEvent->sStackEvent.eType == ZPS_EVENT_TC_STATUS)
    {
        // The result of the trust centre link key exchange. It is handled
        // here and not only in the ZDO handler, so that the application
        // sees it whatever endpoint the stack delivers it on.
        vHandleTrustCentreStatus(psZpsAfEvent);
    }
    else if (psZpsAfEvent->u8EndPoint == sDeviceConfig.u8BasicEndpoint)
    {
        DBG_vPrintf(TRACE_NODE, "AF CALLBACK: Basic endpoint event received\n");
        tsZCL_CallBackEvent sCallBackEvent;
        sCallBackEvent.pZPSevent = &psZpsAfEvent->sStackEvent;
        sCallBackEvent.eEventType = E_ZCL_CBET_ZIGBEE_EVENT;
        vZCL_EventHandler(&sCallBackEvent);
    }
    else if (psZpsAfEvent->u8EndPoint == sDeviceConfig.u8ZdoEndpoint)
    {
        DBG_vPrintf(TRACE_NODE, "AF CALLBACK: ZDO endpoint event received\n");
        vHandleZDOEvents(psZpsAfEvent);
    }

    if (psZpsAfEvent->sStackEvent.eType == ZPS_EVENT_APS_DATA_INDICATION)
    {
        DBG_vPrintf(TRACE_NODE, "AF CALLBACK: ZPS_EVENT_APS_DATA_INDICATION. Freeing APduInstance\n");
        PDUM_eAPduFreeAPduInstance(psZpsAfEvent->sStackEvent.uEvent.sApsDataIndEvent.hAPduInst);
    }
    else if (psZpsAfEvent->sStackEvent.eType == ZPS_EVENT_APS_INTERPAN_DATA_INDICATION)
    {
        DBG_vPrintf(TRACE_NODE, "AF CALLBACK: ZPS_EVENT_APS_INTERPAN_DATA_INDICATION. Freeing APduInstance\n");
        PDUM_eAPduFreeAPduInstance(psZpsAfEvent->sStackEvent.uEvent.sApsInterPanDataIndEvent.hAPduInst);
    }
}

PRIVATE void vHandleZDOEvents(BDB_tsZpsAfEvent *psZpsAfEvent)
{
    ZPS_tsAfEvent *psAfEvent = &(psZpsAfEvent->sStackEvent);
    switch (psAfEvent->eType)
    {
    case ZPS_EVENT_APS_DATA_INDICATION:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Data Indication Status %02x from %04x Src Ep Dst %d Ep %d Profile %04x Cluster %04x\n",
                    psAfEvent->uEvent.sApsDataIndEvent.eStatus,
                    psAfEvent->uEvent.sApsDataIndEvent.uSrcAddress.u16Addr,
                    psAfEvent->uEvent.sApsDataIndEvent.u8SrcEndpoint,
                    psAfEvent->uEvent.sApsDataIndEvent.u8DstEndpoint,
                    psAfEvent->uEvent.sApsDataIndEvent.u16ProfileId,
                    psAfEvent->uEvent.sApsDataIndEvent.u16ClusterId);
        break;

    case ZPS_EVENT_APS_DATA_CONFIRM:
        APP_vBatteryReportConfirmed(psAfEvent->uEvent.sApsDataConfirmEvent.u8Status,
                                    psAfEvent->uEvent.sApsDataConfirmEvent.uDstAddr.u16Addr,
                                    psAfEvent->uEvent.sApsDataConfirmEvent.u8DstEndpoint);
        break;

    case ZPS_EVENT_APS_DATA_ACK:
        break;

    case ZPS_EVENT_NWK_JOINED_AS_ENDDEVICE:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Joined Network Addr %04x Rejoin %d\n",
                    psAfEvent->uEvent.sNwkJoinedEvent.u16Addr,
                    psAfEvent->uEvent.sNwkJoinedEvent.bRejoin);
        break;

    case ZPS_EVENT_NWK_FAILED_TO_JOIN:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Failed To Join 0x%02x Rejoin %d\n",
                    psAfEvent->uEvent.sNwkJoinFailedEvent.u8Status,
                    psAfEvent->uEvent.sNwkJoinFailedEvent.bRejoin);
        break;

    case ZPS_EVENT_NWK_DISCOVERY_COMPLETE:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Discovery Complete 0x%02x\n", psAfEvent->uEvent.sNwkDiscoveryEvent.eStatus);
        break;

    case ZPS_EVENT_NWK_LEAVE_INDICATION:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Leave Indication %016llx Rejoin %d\n",
                    psAfEvent->uEvent.sNwkLeaveIndicationEvent.u64ExtAddr,
                    psAfEvent->uEvent.sNwkLeaveIndicationEvent.u8Rejoin);
        if ((psAfEvent->uEvent.sNwkLeaveIndicationEvent.u64ExtAddr == 0UL) &&
            (psAfEvent->uEvent.sNwkLeaveIndicationEvent.u8Rejoin == 0))
        {
            DBG_vPrintf(TRACE_NODE, "APP-ZDO: LEAVE IND -> For Us No Rejoin\n");
            // The coordinator removed the device: the leave is over and the
            // network records are reset.
            APP_vNotifyLeaveCompleted();
            if (bLeaveRequestedByUser)
            {
                // The leave was requested by the user: the device has to
                // search for a new network after the reboot, as it does
                // when the confirmation of the leave arrives.
                DBG_vPrintf(TRACE_NODE, "APP-ZDO: Leave was requested by the user -> Join requested\n");
                APP_vResetNetworkRecordsAndRequestJoin();
            }
            else
            {
                // The coordinator removed the device, but the user did not:
                // the network records are kept. The network is erased only by
                // a long press of the side button. After the reboot the device
                // rejoins the network it knows.
                DBG_vPrintf(TRACE_NODE, "APP-ZDO: Coordinator leave -> network records kept\n");
            }
            vAHI_SwReset();
        }
        break;

    case ZPS_EVENT_NWK_LEAVE_CONFIRM:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Leave Confirm status %02x Addr %016llx\n",
                    psAfEvent->uEvent.sNwkLeaveConfirmEvent.eStatus,
                    psAfEvent->uEvent.sNwkLeaveConfirmEvent.u64ExtAddr);
        if (psAfEvent->uEvent.sNwkLeaveConfirmEvent.u64ExtAddr == 0UL)
        {
            // The leave is over, whatever its result: a new leave request can
            // be sent now.
            APP_vNotifyLeaveCompleted();
            if (psAfEvent->uEvent.sNwkLeaveConfirmEvent.eStatus != 0x00)
            {
                // The coordinator refused the leave: the device is still on
                // the network. The network records must not be reset and the
                // device must not look for a new network - it would lose the
                // network it is on. The user starts the reset again with the
                // side button.
                DBG_vPrintf(TRACE_NODE, "APP-ZDO: The leave was refused, the device stays on the network\n");
                break;
            }
            DBG_vPrintf(TRACE_NODE, "APP-ZDO: Leave -> Reset Data Structures\n");
            if (bLeaveRequestedByUser)
            {
                // The leave was requested by the user: reset the network
                // records and remember that a new network has to be searched
                // for after the reboot.
                DBG_vPrintf(TRACE_NODE, "APP-ZDO: Leave was requested by the user -> Join requested\n");
                APP_vResetNetworkRecordsAndRequestJoin();
            }
            else
            {
                APP_vResetNetworkRecords();
            }
            vAHI_SwReset();
        }
        break;

    case ZPS_EVENT_NWK_STATUS_INDICATION:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Network status Indication %02x addr %04x\n",
                    psAfEvent->uEvent.sNwkStatusIndicationEvent.u8Status,
                    psAfEvent->uEvent.sNwkStatusIndicationEvent.u16NwkAddr);
        break;

    case ZPS_EVENT_NWK_POLL_CONFIRM:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO:  ZPS_EVENT_NWK_POLL_CONFIRM: %d\n", psAfEvent->uEvent.sNwkPollConfirmEvent.u8Status);
        APP_vHandlePollConfirm(&psAfEvent->uEvent.sNwkPollConfirmEvent);
        break;

    case ZPS_EVENT_NWK_ED_SCAN:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Energy Detect Scan %02x\n", psAfEvent->uEvent.sNwkEdScanConfirmEvent.u8Status);
        break;
    case ZPS_EVENT_ZDO_BIND:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Zdo Bind event\n");
        break;

    case ZPS_EVENT_ZDO_UNBIND:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Zdo Unbiind Event\n");
        break;

    case ZPS_EVENT_ZDO_LINK_KEY:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Zdo Link Key Event Type %d Addr %016llx\n",
                    psAfEvent->uEvent.sZdoLinkKeyEvent.u8KeyType,
                    psAfEvent->uEvent.sZdoLinkKeyEvent.u64IeeeLinkAddr);
        break;

    case ZPS_EVENT_BIND_REQUEST_SERVER:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Bind Request Server Event\n");
        break;

    case ZPS_EVENT_ERROR:
        break;

    case ZPS_EVENT_TC_STATUS:
        break;

    default:
        DBG_vPrintf(TRACE_NODE, "APP-ZDO: Unhandled Event %d\n", psAfEvent->eType);
        break;
    }
}
