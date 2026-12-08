/*
 * flow_model.c - the modelled environment around the real application code.
 *
 * The application files (app_node.c, app_events.c, app_init.c, ...) are the
 * real production sources. This file replaces the parts of the system they
 * cannot reach on the host:
 *
 *   - the PDM: a record store that survives the simulated reboot,
 *   - the Zigbee stack: answers scripted by the test,
 *   - the hardware: the DIO levels the button scanner reads, the ADC, the
 *     software reset.
 *
 * Every function keeps the prototype the SDK header declares, so the
 * application is compiled against the same interface as in the firmware.
 */

#include <jendefs.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "dbg.h"
#include "bdb_api.h"
#include "zcl.h"
#include "zcl_customcommand.h"
#include "OnOff.h"
#include "MultistateInputBasic.h"
#include "Groups.h"
#include "Basic.h"
#include "PowerConfiguration.h"
#include "Identify.h"
#include "PDM.h"
#include "ZQueue.h"
#include "ZTimer.h"
#include "AppHardwareApi.h"
#include "pwrm.h"
#include "zps_apl_af.h"
#include "zps_apl_zdo.h"
#include "zps_apl_aib.h"
#include "zps_nwk_nib.h"

#include "flow_model.h"

/* ------------------------------------------------------------------ */
/* ZCL heap                                                            */
/* ------------------------------------------------------------------ */
/* The SDK keeps the ZCL heap bounds in uint32 fields, which is exact on
 * the 32-bit target but truncates a host address. The allocator is replaced
 * here so that the host build does not care about the heap layout at all.
 */
PUBLIC void *pvZCL_HeapAlloc(void *pvPointer, uint32 u32BytesNeeded, bool_t bClear)
{
    void *pvBlock;

    /* The SDK treats a second allocation of the same block as an error. */
    if (pvPointer != NULL)
    {
        return NULL;
    }

    pvBlock = malloc(u32BytesNeeded);
    if (pvBlock != NULL && bClear)
    {
        memset(pvBlock, 0, u32BytesNeeded);
    }
    return pvBlock;
}

teFlowModel g_Flow;

/* The ZCL heap bounds, pointer sized for the host build. */
uintptr_t g_u32HostZclHeapStart = 0;
uintptr_t g_u32HostZclHeapEnd = 0;
int g_FlowRebootRequested = 0;
/* The DIO level: the buttons are active low, so a set bit means "released".
 * All the buttons are released at the start, exactly as on the device. */
uint32_t g_FlowDioInput = 0xFFFFFFFF;

/* ------------------------------------------------------------------ */
/* PDM                                                                 */
/* ------------------------------------------------------------------ */
/* The PDM contents live in a file. The process is restarted to model a
 * power cycle, so the file is the only thing that survives, exactly as the
 * EEPROM is the only thing that survives on the device.
 */

#define FLOW_PDM_MAX_RECORDS  8
#define FLOW_NODE_STATE_LENGTH 1  /* sizeof(teNodeState): a short enum */
#define FLOW_CONFIG_LENGTH    2  /* sizeof(tsCLD_Configuration): zenum8 + zbool */
#define FLOW_PDM_MAX_DATA     64

typedef struct
{
    uint16 u16Id;
    uint16 u16Length;
    uint8  au8Data[FLOW_PDM_MAX_DATA];
} tsFlowPdmRecord;

PRIVATE tsFlowPdmRecord asPdmRecords[FLOW_PDM_MAX_RECORDS];
PRIVATE char szPdmFilePath[512];
PRIVATE bool_t bPdmLoaded = FALSE;

void Flow_vSetPdmFile(const char *pcszPath)
{
    strncpy(szPdmFilePath, pcszPath, sizeof(szPdmFilePath) - 1);
    szPdmFilePath[sizeof(szPdmFilePath) - 1] = '\0';
    bPdmLoaded = FALSE;
}

PRIVATE void vPdmLoad(void)
{
    FILE *pf;
    uint16 u16Count = 0;
    uint16 i;

    if (bPdmLoaded)
    {
        return;
    }
    bPdmLoaded = TRUE;
    memset(asPdmRecords, 0, sizeof(asPdmRecords));
    if (szPdmFilePath[0] == '\0')
    {
        return;
    }
    pf = fopen(szPdmFilePath, "rb");
    if (pf == NULL)
    {
        return;
    }
    if (fread(&u16Count, sizeof(u16Count), 1, pf) == 1)
    {
        for (i = 0; (i < u16Count) && (i < FLOW_PDM_MAX_RECORDS); i++)
        {
            uint16 u16Id = 0;
            uint16 u16Length = 0;
            if (fread(&u16Id, sizeof(u16Id), 1, pf) != 1)
            {
                break;
            }
            if (fread(&u16Length, sizeof(u16Length), 1, pf) != 1)
            {
                break;
            }
            if (u16Length > FLOW_PDM_MAX_DATA)
            {
                break;
            }
            asPdmRecords[i].u16Id = u16Id;
            asPdmRecords[i].u16Length = u16Length;
            if (u16Length > 0)
            {
                if (fread(asPdmRecords[i].au8Data, 1, u16Length, pf) != u16Length)
                {
                    break;
                }
            }
        }
    }
    fclose(pf);
}

PRIVATE void vPdmStore(void)
{
    FILE *pf;
    uint16 u16Count = 0;
    uint16 i;

    if (szPdmFilePath[0] == '\0')
    {
        return;
    }
    for (i = 0; i < FLOW_PDM_MAX_RECORDS; i++)
    {
        if (asPdmRecords[i].u16Length > 0)
        {
            u16Count++;
        }
    }
    pf = fopen(szPdmFilePath, "wb");
    if (pf == NULL)
    {
        return;
    }
    fwrite(&u16Count, sizeof(u16Count), 1, pf);
    for (i = 0; i < FLOW_PDM_MAX_RECORDS; i++)
    {
        if (asPdmRecords[i].u16Length > 0)
        {
            fwrite(&asPdmRecords[i].u16Id, sizeof(asPdmRecords[i].u16Id), 1, pf);
            fwrite(&asPdmRecords[i].u16Length, sizeof(asPdmRecords[i].u16Length), 1, pf);
            fwrite(asPdmRecords[i].au8Data, 1, asPdmRecords[i].u16Length, pf);
        }
    }
    fclose(pf);
}

PRIVATE tsFlowPdmRecord *psPdmSlot(uint16 u16Id)
{
    uint16 i;

    for (i = 0; i < FLOW_PDM_MAX_RECORDS; i++)
    {
        if (asPdmRecords[i].u16Length == 0)
        {
            asPdmRecords[i].u16Id = u16Id;
            return &asPdmRecords[i];
        }
    }
    return NULL;
}

PRIVATE tsFlowPdmRecord *psPdmFind(uint16 u16Id)
{
    uint16 i;

    for (i = 0; i < FLOW_PDM_MAX_RECORDS; i++)
    {
        if ((asPdmRecords[i].u16Length > 0) && (asPdmRecords[i].u16Id == u16Id))
        {
            return &asPdmRecords[i];
        }
    }
    return NULL;
}

PRIVATE void vPdmDelete(uint16 u16Id)
{
    uint16 i;

    for (i = 0; i < FLOW_PDM_MAX_RECORDS; i++)
    {
        if ((asPdmRecords[i].u16Length > 0) && (asPdmRecords[i].u16Id == u16Id))
        {
            memset(&asPdmRecords[i], 0, sizeof(asPdmRecords[i]));
        }
    }
}

/* The counters the test reads. They describe the PDM, so they follow it. */
uint8_t Flow_u8GetPdmHasNodeState(void)
{
    vPdmLoad();
    return (psPdmFind(FLOW_PDM_ID_NODE_STATE) != NULL) ? 1 : 0;
}

uint8_t Flow_u8GetPdmNodeStateValue(void)
{
    tsFlowPdmRecord *psRec;
    uint32_t u32State = 0;

    vPdmLoad();
    psRec = psPdmFind(FLOW_PDM_ID_NODE_STATE);
    if (psRec != NULL)
    {
        memcpy(&u32State, psRec->au8Data, (psRec->u16Length < FLOW_NODE_STATE_LENGTH) ? psRec->u16Length : FLOW_NODE_STATE_LENGTH);
    }
    return (uint8_t)u32State;
}

uint8_t Flow_u8GetPdmNodeState(void)
{
    return Flow_u8GetPdmNodeStateValue();
}

uint32_t Flow_u32GetPdmFormat(void)
{
    tsFlowPdmRecord *psRec;
    uint32_t u32Format = 0;

    vPdmLoad();
    psRec = psPdmFind(FLOW_PDM_ID_FORMAT);
    if (psRec != NULL)
    {
        memcpy(&u32Format, psRec->au8Data, (psRec->u16Length < 4) ? psRec->u16Length : 4);
    }
    return u32Format;
}

uint8_t Flow_u8GetPdmHasConfig(void)
{
    vPdmLoad();
    return (psPdmFind(FLOW_PDM_ID_CONFIGURATION) != NULL) ? 1 : 0;
}

uint8_t Flow_u8GetPdmConfigMode(void)
{
    tsFlowPdmRecord *psRec;

    vPdmLoad();
    psRec = psPdmFind(FLOW_PDM_ID_CONFIGURATION);
    return (psRec != NULL) ? psRec->au8Data[0] : 0;
}

uint8_t Flow_u8GetPdmConfigPreventReset(void)
{
    tsFlowPdmRecord *psRec;
    uint32_t u32Prevent = 0;

    vPdmLoad();
    psRec = psPdmFind(FLOW_PDM_ID_CONFIGURATION);
    if (psRec != NULL)
    {
        memcpy(&u32Prevent, &psRec->au8Data[1], 1);
    }
    return (uint8_t)u32Prevent;
}

void Flow_vSetPdmNodeState(uint8_t u8Has, uint8_t u8State)
{
    tsFlowPdmRecord *psRec;
    uint32_t u32State = u8State;

    vPdmLoad();
    psRec = psPdmFind(FLOW_PDM_ID_NODE_STATE);
    if (u8Has)
    {
        if (psRec == NULL)
        {
            psRec = psPdmSlot(FLOW_PDM_ID_NODE_STATE);
        }
        /* The application stores the node state as an enum, so the record
         * holds four bytes. The application refuses a record of any other
         * length, so the length has to be right here as well. */
        psRec->u16Length = FLOW_NODE_STATE_LENGTH;
        psRec->au8Data[0] = (uint8_t)u32State;
    }
    else
    {
        vPdmDelete(FLOW_PDM_ID_NODE_STATE);
    }
    vPdmStore();
}

void Flow_vSetPdmConfig(uint8_t u8Has, uint8_t u8Mode, uint8_t u8PreventReset)
{
    tsFlowPdmRecord *psRec;
    uint32_t u32Prevent = u8PreventReset;

    vPdmLoad();
    psRec = psPdmFind(FLOW_PDM_ID_CONFIGURATION);
    if (u8Has)
    {
        if (psRec == NULL)
        {
            psRec = psPdmSlot(FLOW_PDM_ID_CONFIGURATION);
        }
        /* The layout of tsCLD_Configuration: zenum8 mode at offset 0,
         * zbool (an int) prevent reset at offset 4. The application reads
         * the record into that structure, so the bytes have to match. */
        psRec->u16Length = FLOW_CONFIG_LENGTH;
        memset(psRec->au8Data, 0, FLOW_CONFIG_LENGTH);
        psRec->au8Data[0] = u8Mode;
        psRec->au8Data[1] = u8PreventReset;
    }
    else
    {
        vPdmDelete(FLOW_PDM_ID_CONFIGURATION);
    }
    vPdmStore();
}

void Flow_vSetPdmFormat(uint8_t u8Has, uint32_t u32Format)
{
    tsFlowPdmRecord *psRec;

    vPdmLoad();
    psRec = psPdmFind(FLOW_PDM_ID_FORMAT);
    if (u8Has)
    {
        if (psRec == NULL)
        {
            psRec = psPdmSlot(FLOW_PDM_ID_FORMAT);
        }
        psRec->u16Length = 4;
        memcpy(psRec->au8Data, &u32Format, 4);
    }
    else
    {
        vPdmDelete(FLOW_PDM_ID_FORMAT);
    }
    vPdmStore();
}

PUBLIC PDM_teStatus PDM_eInitialise(uint8 u8NumberOfEEPROMsegments)
{
    (void)u8NumberOfEEPROMsegments;
    vPdmLoad();
    return PDM_E_STATUS_OK;
}

PUBLIC PDM_teStatus PDM_eSaveRecordData(uint16 u16IdValue, void *pvDataBuffer, uint16 u16Datalength)
{
    tsFlowPdmRecord *psRec;

    vPdmLoad();
    if (g_Flow.bPdmSaveFails)
    {
        return PDM_E_STATUS_NOT_SAVED;
    }
    if (g_Flow.bPdmFull)
    {
        return PDM_E_STATUS_PDM_FULL;
    }
    if (u16Datalength > FLOW_PDM_MAX_DATA)
    {
        return PDM_E_STATUS_NOT_SAVED;
    }
    psRec = psPdmFind(u16IdValue);
    if (psRec == NULL)
    {
        uint16 i;
        for (i = 0; i < FLOW_PDM_MAX_RECORDS; i++)
        {
            if (asPdmRecords[i].u16Length == 0)
            {
                psRec = &asPdmRecords[i];
                psRec->u16Id = u16IdValue;
                break;
            }
        }
        if (psRec == NULL)
        {
            return PDM_E_STATUS_PDM_FULL;
        }
    }
    psRec->u16Length = u16Datalength;
    memcpy(psRec->au8Data, pvDataBuffer, u16Datalength);
    if (getenv("FLOW_DEBUG"))
    {
        int k;
        printf("[pdm] save id=0x%x len=%d data=", u16IdValue, u16Datalength);
        for (k = 0; k < (int)u16Datalength; k++)
        {
            printf("%02x ", psRec->au8Data[k]);
        }
        printf("\n");
    }
    vPdmStore();

    if (u16IdValue == FLOW_PDM_ID_NODE_STATE)
    {
        uint32_t u32State = 0;
        memcpy(&u32State, pvDataBuffer, (u16Datalength < FLOW_NODE_STATE_LENGTH) ? u16Datalength : FLOW_NODE_STATE_LENGTH);
        g_Flow.u8NodeState = (uint8_t)u32State;
        g_Flow.u8PdmHasNodeState = 1;
        g_Flow.u32NodeStateSaves++;
    }
    else if (u16IdValue == FLOW_PDM_ID_CONFIGURATION)
    {
        uint32_t u32Prevent = 0;
        g_Flow.u8ConfigMode = ((uint8_t *)pvDataBuffer)[0];
        memcpy(&u32Prevent, &((uint8_t *)pvDataBuffer)[1], 1);
        g_Flow.u8ConfigPreventReset = (uint8_t)u32Prevent;
        g_Flow.u8PdmHasConfig = 1;
    }
    else if (u16IdValue == FLOW_PDM_ID_FORMAT)
    {
        memcpy(&g_Flow.u32Format, pvDataBuffer, 4);
        g_Flow.u8PdmHasFormat = 1;
    }
    return PDM_E_STATUS_OK;
}

PUBLIC PDM_teStatus PDM_eReadDataFromRecord(uint16 u16IdValue, void *pvDataBuffer, uint16 u16DataBufferLength, uint16 *pu16DataBytesRead)
{
    tsFlowPdmRecord *psRec;

    vPdmLoad();
    if (g_Flow.bPdmReadFails)
    {
        *pu16DataBytesRead = 0;
        return PDM_E_STATUS_NOT_SAVED;
    }
    psRec = psPdmFind(u16IdValue);
    if (getenv("FLOW_DEBUG"))
    {
        printf("[pdm] read id=0x%x found=%d len=%d buffer=%d\n",
               u16IdValue, psRec != NULL, psRec ? psRec->u16Length : -1, u16DataBufferLength);
    }
    if (psRec == NULL)
    {
        *pu16DataBytesRead = 0;
        return PDM_E_STATUS_NOT_SAVED;
    }
    if (psRec->u16Length > u16DataBufferLength)
    {
        *pu16DataBytesRead = 0;
        return PDM_E_STATUS_NOT_SAVED;
    }
    memcpy(pvDataBuffer, psRec->au8Data, psRec->u16Length);
    *pu16DataBytesRead = psRec->u16Length;
    return PDM_E_STATUS_OK;
}

PUBLIC void PDM_vDeleteDataRecord(uint16 u16IdValue)
{
    vPdmLoad();
    vPdmDelete(u16IdValue);
    vPdmStore();

    if (u16IdValue == FLOW_PDM_ID_CONFIGURATION)
    {
        g_Flow.u8PdmHasConfig = 0;
        g_Flow.u8ConfigMode = 0;
        g_Flow.u8ConfigPreventReset = 0;
        g_Flow.u32ConfigResets++;
    }
    else if (u16IdValue == FLOW_PDM_ID_NODE_STATE)
    {
        g_Flow.u8PdmHasNodeState = 0;
    }
    else if (u16IdValue == FLOW_PDM_ID_FORMAT)
    {
        g_Flow.u8PdmHasFormat = 0;
    }
}


/* ------------------------------------------------------------------ */
/* Zigbee stack                                                        */
/* ------------------------------------------------------------------ */

/* The application initialises the stack like this on every boot. */
PUBLIC ZPS_teStatus ZPS_eAplAfInit(void) { return ZPS_E_SUCCESS; }
PUBLIC void ZPS_vSetKeys(void) {}
PUBLIC void ZPS_vExtendedStatusSetCallback(tpfExtendedStatusCallBack cb) { (void)cb; }

/* The end device timeout and the rejoin policy are set before the leave. */
PUBLIC bool zps_bAplAfSetEndDeviceTimeout(void *pvApl, uint8 u8Timeout)
{
    (void)pvApl; (void)u8Timeout;
    return TRUE;
}
PUBLIC void ZPS_vNwkNibSetLeaveAllowed(void *pvNwk, bool_t bLeave) { (void)pvNwk; (void)bLeave; }
PUBLIC void ZPS_vNwkNibSetLeaveRejoin(void *pvNwk, bool_t bRejoin) { (void)pvNwk; (void)bRejoin; }
PUBLIC ZPS_teStatus zps_eAplAibSetApsUseExtendedPanId(void *pvApl, uint64 u64ExtPanId)
{
    (void)pvApl; (void)u64ExtPanId;
    return ZPS_E_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* AIB (the APS information base of the stack)                         */
/* ------------------------------------------------------------------ */
/* The BDB reads the default link key and the install code flag from the
 * AIB, so the model has to provide a real one. The key bytes are the
 * well known ZigBee default key, they are not secret. */
PRIVATE ZPS_tsAplApsKeyDescriptorEntry sFlowDefaultTCAPSLinkKey =
{
    .u32OutgoingFrameCounter = 0,
    .u16ExtAddrLkup = 0,
    .au8LinkKey = {0x5A, 0x69, 0x0B, 0x57, 0x82, 0x95, 0xE8, 0xCC,
                   0x05, 0x7C, 0x76, 0x37, 0xF1, 0x30, 0xE7, 0x75},
};

PRIVATE ZPS_tsAplApsKeyDescriptorEntry sFlowDistributedLinkKey =
{
    .u32OutgoingFrameCounter = 0,
    .u16ExtAddrLkup = 0,
    .au8LinkKey = {0x5A, 0x69, 0x0B, 0x57, 0x82, 0x95, 0xE8, 0xCC,
                   0x05, 0x7C, 0x76, 0x37, 0xF1, 0x30, 0xE7, 0x75},
};

PRIVATE ZPS_tsAplApsKeyDescriptorEntry sFlowGlobalLinkKey =
{
    .u32OutgoingFrameCounter = 0,
    .u16ExtAddrLkup = 0,
    .au8LinkKey = {0x5A, 0x69, 0x0B, 0x57, 0x82, 0x95, 0xE8, 0xCC,
                   0x05, 0x7C, 0x76, 0x37, 0xF1, 0x30, 0xE7, 0x75},
};

PRIVATE uint32 sFlowIncomingFrameCounter = 0;

/* The APS channel mask. The BDB backs it up during the rejoin. */
PRIVATE uint32 sFlowApsChannelMask[4] = {0x0000FFF8, 0, 0, 0};

/* The default link keys the SDK expects to find. */
PUBLIC ZPS_tsAplApsKeyDescriptorEntry *psAplDefaultDistributedAPSLinkKey = &sFlowDistributedLinkKey;
PUBLIC ZPS_tsAplApsKeyDescriptorEntry *psAplDefaultGlobalAPSLinkKey = &sFlowGlobalLinkKey;

PRIVATE ZPS_tsAplAib sFlowAib =
{
    /* A trust centre of 0xFFFFFFFFFFFFFFFF means: no trust centre, the
     * TCLK procedure is skipped. Anything else means a centralised
     * network, and the TCLK exchange runs after the join. */
    .u64ApsTrustCenterAddress = 0x0000000000000000,
    .u64ApsUseExtendedPanid = 0x0000000000000000,
    .bApsDesignatedCoordinator = FALSE,
    .bApsUseInsecureJoin = TRUE,
    .bDecryptInstallCode = FALSE,
    .u8KeyType = 0,
    .u8ApsNonMemberRadius = 0,
    .u8ApsInterframeDelay = 0,
    .u8ApsLastChannelEnergy = 0,
    .u8ApsLastChannelFailureRate = 0,
    .u8ApsChannelTimer = 0,
    .u8ApsMaxWindowSize = 0,
    .psAplApsmeAibBindingTable = NULL,
    .psAplApsmeGroupTable = NULL,
    .psAplDeviceKeyPairTable = NULL,
    .psAplDefaultTCAPSLinkKey = &sFlowDefaultTCAPSLinkKey,
    .bParentAnnouncePending = FALSE,
    .bUseInstallCode = FALSE,
    .u16ApsSecurityTimeOutPeriod = 0,
    .pu32IncomingFrameCounter = &sFlowIncomingFrameCounter,
    .pau32ApsChannelMask = sFlowApsChannelMask,
};

/* The network handle the application uses to reach the network. */
PUBLIC void *zps_pvAplZdoGetNwkHandle(void *) { return (void *)&g_Flow; }

/* The NIB of that network. The BDB writes into it during the rejoin.
 * The handle itself is in the stubs, the storage is here. */
PRIVATE ZPS_tsNwkNib sFlowNwkNib;
void *Flow_pvGetNwkNib(void)
{
    return &sFlowNwkNib;
}
PUBLIC uint8 zps_u8GetLocalScanDuration(void *pvApl) { (void)pvApl; return 4; }
PUBLIC ZPS_tsAplAib *zps_psAplAibGetAib(void *) { return &sFlowAib; }

/* The network records the application saves on a stack reset. */
PUBLIC void zps_vDefaultStack(void *pvApl) { (void)pvApl; }
PUBLIC void zps_vSaveAllZpsRecords(void *pvApl) { (void)pvApl; }

/* The keep alive the application sends while it waits for the leave. */
PUBLIC ZPS_teStatus zps_eAplAfSendKeepAlive(void *pvApl)
{
    (void)pvApl;
    g_Flow.u32KeepAlives++;
    return ZPS_E_SUCCESS;
}

/* The leave request. This is the one call where the model's answer decides
 * whether the application waits for a confirmation or gives up. */
PUBLIC ZPS_teStatus zps_eAplZdoLeaveNetwork(void *pvApl, uint64 u64Addr, bool bRemoveChildren, bool bRejoin)
{
    (void)pvApl; (void)u64Addr; (void)bRemoveChildren; (void)bRejoin;
    g_Flow.u32LeaveRequests++;
    if (g_Flow.eLeaveMode == FLOW_LEAVE_FAIL)
    {
        /* The stack refuses the request: the application has to force the
         * reset itself. */
        return (ZPS_teStatus)1; /* ZPS_E_FAILURE */
    }
    if (g_Flow.bLeaveInFlight && (g_Flow.eLeaveMode != FLOW_LEAVE_MANY))
    {
        /* A leave is already on its way to the coordinator. The stack takes
         * one at a time, so the second request is refused. The refusal says
         * nothing about the fate of the first leave: it is still running
         * and its confirmation still comes. */
        return (ZPS_teStatus)1; /* ZPS_E_FAILURE */
    }
    g_Flow.bLeaveInFlight = 1;
    return ZPS_E_SUCCESS;
}

/* The rejoin the application asks for when the coordinator stopped
 * acknowledging its reports. The model counts the requests. */
PUBLIC ZPS_teStatus zps_eAplZdoRejoinNetwork(void *pvApl, bool_t bRejoinSameNwk, bool_t bRejoinWithScanning)
{
    (void)pvApl; (void)bRejoinSameNwk; (void)bRejoinWithScanning;
    g_Flow.u32RejoinRequests++;
    return ZPS_E_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* The scan and the join, driven by the real BDB state machine          */
/* ------------------------------------------------------------------ */

/* The BDB asks the stack to scan one channel. The model counts the scans
 * and remembers the channels: this is what the energy cost of one steering
 * pass is made of - the radio is on for every one of them. */
PUBLIC ZPS_teStatus zps_eAplZdoDiscoverNetworks(void *pvApl, uint32 u32ChannelMask)
{
    uint32 u32Channel;

    (void)pvApl;
    g_Flow.u32Scans++;
    if (getenv("FLOW_DEBUG_SCAN")) { printf("[scan] mask=0x%x\n", u32ChannelMask); }
    for (u32Channel = 11; u32Channel <= 26; u32Channel++)
    {
        if (u32ChannelMask & (1UL << u32Channel))
        {
            if (g_Flow.u32ScanCount < 40)
            {
                g_Flow.u32ScannedChannels[g_Flow.u32ScanCount] = u32Channel;
                g_Flow.u32ScanCount++;
            }
        }
    }
    /* The stack takes the scan and answers later with the result. */
    return ZPS_E_SUCCESS;
}

/* The networks the scan found. */
PRIVATE ZPS_tsNwkNetworkDescr sFlowNetworks[4];

PUBLIC ZPS_tsNwkNetworkDescr *ZPS_psGetNetworkDescriptors(uint8 *pu8NumberOfNetworks)
{
    *pu8NumberOfNetworks = g_Flow.u8NumNetworks;
    if (g_Flow.u8NumNetworks == 0)
    {
        return NULL;
    }
    return sFlowNetworks;
}

/* The join attempt. */
PUBLIC ZPS_teStatus zps_eAplZdoJoinNetwork(void *pvApl, ZPS_tsNwkNetworkDescr *psDescr)
{
    (void)pvApl; (void)psDescr;
    g_Flow.u32JoinAttempts++;
    if (g_Flow.u32JoinFailures < g_Flow.u32JoinRefusals)
    {
        g_Flow.u32JoinFailures++;
        return (ZPS_teStatus)1; /* ZPS_E_FAILURE */
    }
    return ZPS_E_SUCCESS;
}

/* The join succeeded: the stack gives the key descriptor of the network
 * key, so that the BDB can compare it with the trust centre link key. */
PRIVATE ZPS_tsAplApsKeyDescriptorEntry sFlowKeyDescriptor;

PUBLIC ZPS_tsAplApsKeyDescriptorEntry *zps_psFindKeyDescr(void *pvApl, uint64 u64DeviceAddr, uint32 *pu32Index)
{
    (void)pvApl; (void)u64DeviceAddr;
    if (pu32Index != NULL)
    {
        *pu32Index = 0;
    }
    return &sFlowKeyDescriptor;
}

/* The address of the device that joined. */
PUBLIC uint64 zps_u64AplZdoLookupIeeeAddr(uint16 u16NwkAddr)
{
    (void)u16NwkAddr;
    return 0x0102030405060708ULL;
}

/* The permit joining request the BDB broadcasts after a successful join. */
PUBLIC ZPS_teStatus zps_eAplZdoSendMgmtPermitJoinRequest(void *pvApl, uint64 u64DstAddr, uint8 u8Duration, bool_t bFCapability, uint8 u8TCSignificance)
{
    (void)pvApl; (void)u64DstAddr; (void)u8Duration; (void)bFCapability; (void)u8TCSignificance;
    return ZPS_E_SUCCESS;
}

/* The node descriptor response of the trust centre. The BDB looks at the
 * server mask: a trust centre that reports 21 or more is an r21 one, and
 * the link key exchange continues; anything else ends the exchange. */
PRIVATE uint8 g_FlowNodeDescStatus = 0;
PRIVATE uint8 g_FlowNodeDescR21 = 1;

void Flow_vSetNodeDescResponse(uint8_t u8Status, uint8_t u8R21)
{
    g_FlowNodeDescStatus = u8Status;
    g_FlowNodeDescR21 = u8R21;
}

PUBLIC bool zps_bAplZdpUnpackNodeDescResponse(ZPS_tsAfEvent *psZdoServerEvent, ZPS_tsAfZdpEvent *psReturnStruct)
{
    (void)psZdoServerEvent;
    psReturnStruct->uZdpData.sNodeDescRsp.u8Status = g_FlowNodeDescStatus;
    psReturnStruct->uZdpData.sNodeDescRsp.u16NwkAddrOfInterest = 0;
    psReturnStruct->uZdpData.sNodeDescRsp.sNodeDescriptor.u16ServerMask = 0;
    if (g_FlowNodeDescR21)
    {
        /* The server mask, bit 9 is the device type and the bits above it
         * carry the version: 21 is what the BDB looks for. */
        psReturnStruct->uZdpData.sNodeDescRsp.sNodeDescriptor.u16ServerMask = (21 << 9);
    }
    return TRUE;
}

/* The leave confirmation clears the pending leave. */
void Flow_vLeaveConfirmed(void)
{
    g_Flow.bLeaveInFlight = 0;
}

/* The networks the scan finds. */
void Flow_vSetScanNetworks(uint8_t u8Count, uint8_t u8PermitJoin)
{
    uint8 i;

    g_Flow.u8NumNetworks = (u8Count > 4) ? 4 : u8Count;
    g_Flow.u8NetworksPermitJoin = u8PermitJoin;
    for (i = 0; i < g_Flow.u8NumNetworks; i++)
    {
        memset(&sFlowNetworks[i], 0, sizeof(sFlowNetworks[i]));
        sFlowNetworks[i].u64ExtPanId = 0x1122334455667788ULL + i;
        sFlowNetworks[i].u8LogicalChan = 15;
        sFlowNetworks[i].u8StackProfile = 2;
        sFlowNetworks[i].u8ZigBeeVersion = 2;
        sFlowNetworks[i].u8PermitJoining = u8PermitJoin;
        sFlowNetworks[i].u8RouterCapacity = 1;
        sFlowNetworks[i].u8EndDeviceCapacity = 1;
    }
}

/* The poll the application sends while it is joined. */
PUBLIC ZPS_teStatus zps_eAplZdoPoll(void *pvApl)
{
    (void)pvApl;
    g_Flow.u32Polls++;
    return ZPS_E_SUCCESS;
}

/* The network the application believes it is on. */
PUBLIC uint64 ZPS_u64NwkNibGetExtAddr(void *pvNwk) { (void)pvNwk; return 0x0102030405060708ULL; }
PUBLIC uint16 ZPS_u16NwkNibGetNwkAddr(void *pvNwk) { (void)pvNwk; return 0x1234; }
PUBLIC uint16 ZPS_u16NwkNibFindNwkAddr(void *pvNwk, uint64 u64ExtAddr) { (void)pvNwk; (void)u64ExtAddr; return 0x1234; }
PUBLIC uint64 ZPS_u64NwkNibFindExtAddr(void *pvNwk, uint16 u16NwkAddr) { (void)pvNwk; (void)u16NwkAddr; return 0x0102030405060708ULL; }
PUBLIC uint64 ZPS_u64NwkNibGetEpid(void *pvNwk) { (void)pvNwk; return 0x0102030405060709ULL; }
PUBLIC bool_t ZPS_bNwkNibAddrMapAddEntry(void *pvNwk, uint16 u16NwkAddr, uint64 u64ExtAddr, bool_t bCheckNeighborTable)
{
    (void)pvNwk; (void)u16NwkAddr; (void)u64ExtAddr; (void)bCheckNeighborTable;
    return TRUE;
}
PUBLIC bool_t ZPS_vNwkGetPermitJoiningStatus(void *pvNwk) { (void)pvNwk; return TRUE; }

/* ------------------------------------------------------------------ */
/* BDB                                                                 */
/* ------------------------------------------------------------------ */

/* The steering request. The outcome is scripted: the test delivers the
 * BDB event explicitly, so that every ordering (immediate, late, never)
 * can be exercised. */
/* The real BDB_eNsStartNwkSteering() comes from the SDK (bdb_ns.c). The
 * model only needs to see that a steering attempt was started, which the
 * test learns from the counters the BDB event handler maintains. */


/* ------------------------------------------------------------------ */
/* Hardware                                                            */
/* ------------------------------------------------------------------ */

/* The software reset. The processor does not come back on the host, so the
 * model records the request and the test re-runs the boot sequence. */
PUBLIC void vAHI_SwReset(void)
{
    g_Flow.u32SwResets++;
    g_FlowRebootRequested = 1;
    /* On the device the reset does not come back: the chip restarts and
     * every static variable starts from zero again. The process ends here
     * for the same reason - the PDM file is what survives, like the EEPROM.
     */
    printf("RESET\n");
    fflush(stdout);
    exit(FLOW_EXIT_REBOOT);
}

/* The DIO block. The test drives the button levels through g_FlowDioInput. */
PUBLIC void vAHI_DioSetOutput(uint32 u32TurnOnMask, uint32 u32TurnOffMask) { (void)u32TurnOnMask; (void)u32TurnOffMask; }
PUBLIC void vAHI_DioSetDirection(uint32 u32Inputs, uint32 u32Outputs) { (void)u32Inputs; (void)u32Outputs; }
PUBLIC void vAHI_DioSetPullup(uint32 u32On, uint32 u32Off) { (void)u32On; (void)u32Off; }
PUBLIC uint32 u32AHI_DioReadInput(void) { return g_FlowDioInput; }
PUBLIC uint32 u32AHI_DioWakeStatus(void) { return 0; }
PUBLIC void vAHI_DioWakeEdge(uint32 u32Rising, uint32 u32Falling) { (void)u32Rising; (void)u32Falling; }
PUBLIC void vAHI_DioWakeEnable(uint32 u32Enable, uint32 u32Disable) { (void)u32Enable; (void)u32Disable; }

/* The analogue domain and the clock. The regulator is enabled right away:
 * the firmware waits for it in vAPConfigure() and would hang otherwise. */
PUBLIC void vAHI_ApConfigure(bool_t bAPRegulator, bool_t bIntEnable, uint8 u8SampleSelect,
                             uint8 u8ClockDivRatio, bool_t bRefSelect)
{
    (void)bAPRegulator; (void)bIntEnable; (void)u8SampleSelect;
    (void)u8ClockDivRatio; (void)bRefSelect;
}
PUBLIC bool_t bAHI_APRegulatorEnabled(void) { return TRUE; }

/* The clock: the firmware waits for the crystal and then switches to the
 * high speed RC. On the host both are instant. */
PUBLIC bool_t bAHI_GetClkSource(void) { return FALSE; }
PUBLIC bool_t bAHI_SetClockRate(uint8 u8Speed) { (void)u8Speed; return TRUE; }

/* The watchdog and the debug UART. */
PUBLIC void vAHI_WatchdogRestart(void) {}
PUBLIC void vAHI_UartDisable(uint8 u8Uart) { (void)u8Uart; }

/* The radio. The device sleeps with the radio off, and the wake-up callback
 * restores it - that is the point of the quiet window: the battery is
 * measured before this call, i.e. while the radio is still off. */
PUBLIC void vMAC_RestoreSettings(void) { g_Flow.bRadioOn = TRUE; }

/* The stack task and the MAC settings. Both are in the ARM library and are
 * not declared in any header the application includes, so the prototypes
 * here are the ones of the library. */
PUBLIC void zps_taskZPS(void) {}
PUBLIC void vAppApiDefSaveMacSettings(void) {}

/* The network manager state and the handles the BDB and the ZCL ask for.
 * The device is an end device on a network, so the state is the one of a
 * joined end device.
 *
 * The NIB has to be a real object: the BDB writes the extended PAN id into
 * it during the rejoin (bdb_start.c), so a NULL handle would take the
 * whole steering pass down. */
PRIVATE ZPS_tsNwkNib sFlowNwkNib;

PUBLIC uint8 ZPS_u8NwkManagerState(void) { return 0; }
PUBLIC bool_t ZPS_bAplDoesDeviceSupportFragmentation(void *pvApl) { (void)pvApl; return FALSE; }
PUBLIC ZPS_tsNwkNib *ZPS_psNwkNibGetHandle(void *pvNwk) { (void)pvNwk; return &sFlowNwkNib; }
PUBLIC void *ZPS_pvNwkGetHandle(void) { return &sFlowNwkNib; }

/* The ADC the battery measurement uses. */
PUBLIC void vAHI_AdcEnable(bool_t bContinuous, bool_t bInputRange, uint8 u8Source) { (void)bContinuous; (void)bInputRange; (void)u8Source; g_Flow.u32AdcEnables++; }
PUBLIC void vAHI_AdcDisable(void) {}

PUBLIC uint16 u16AHI_AdcRead(void)
{
    g_Flow.u32AdcReads++;
    /* A scripted sequence, when the test sets one: this is what makes the
     * median of the capture testable - one reading can be an outlier. */
    if (g_Flow.u8AdcSequenceIndex < g_Flow.u8AdcSequenceCount)
    {
        return g_Flow.au16AdcSequence[g_Flow.u8AdcSequenceIndex++];
    }
    return g_Flow.u16AdcValue;
}

PUBLIC void Flow_vSetAdcSequence(const uint16 *pu16Values, uint8 u8Count)
{
    uint8 u8Idx;
    for (u8Idx = 0; (u8Idx < u8Count) && (u8Idx < FLOW_MAX_ADC_SEQUENCE); u8Idx++)
    {
        g_Flow.au16AdcSequence[u8Idx] = pu16Values[u8Idx];
    }
    g_Flow.u8AdcSequenceCount = u8Count;
    g_Flow.u8AdcSequenceIndex = 0;
}
/* The ADC reports that the conversion is still running once, then that it
 * is done. The application polls in a loop, so a poll that always returned
 * TRUE would hang it. */
PRIVATE bool_t bAdcConversionRunning = FALSE;
PUBLIC void vAHI_AdcStartSample(void)
{
    bAdcConversionRunning = TRUE;
    g_Flow.u32AdcSamples++;
    /* A measurement taken while the radio is already restored reads too
     * low, because the radio draws its current from the same supply. The
     * quiet window of the wake-up is the only place where a measurement is
     * allowed to happen. */
    if (g_Flow.bRadioOn)
    {
        g_Flow.u32AdcSamplesWhileRadioOn++;
    }
}
PUBLIC bool_t bAHI_AdcPoll(void)
{
    if (bAdcConversionRunning)
    {
        bAdcConversionRunning = FALSE;
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* The APS frames                                                      */
/* ------------------------------------------------------------------ */
/*
 * The ZCL transmit path calls the APS synchronously inside
 * eZCL_TransmitDataRequest(), so the order in which these functions are
 * called IS the order in which the frames were handed to the stack.
 *
 * The ZCL packs the cluster and the endpoints into one word:
 *   (u16ClusterId << 16) | (u8DstEndpoint << 8) | u8SrcEndpoint
 * (zps_apl_af.h), so the frame can be identified here.
 */
PRIVATE void vRecordApsFrame(uint8 u8Mode, uint32 u32ClId_DstEp_SrcEp, uint16 u16DestAddr,
                             PDUM_thAPduInstance hAPduInst)
{
    if (g_Flow.u32ApsFrames >= FLOW_MAX_APS_FRAMES)
    {
        return;
    }
    tsFlowApsFrame *psFrame = &g_Flow.sApsFrames[g_Flow.u32ApsFrames];
    psFrame->u16ClusterId = (uint16)((u32ClId_DstEp_SrcEp >> 16) & 0xFFFF);
    psFrame->u8DstEndpoint = (uint8)((u32ClId_DstEp_SrcEp >> 8) & 0xFF);
    psFrame->u8SrcEndpoint = (uint8)(u32ClId_DstEp_SrcEp & 0xFF);
    psFrame->u16DestAddr = u16DestAddr;
    psFrame->u8Mode = u8Mode;
    psFrame->u16PayloadSize = 0;
    memset(psFrame->au8Payload, 0, sizeof(psFrame->au8Payload));
    /* What the state of the radio and of the ADC was when this frame went
     * out. The battery has to be measured while the radio is still off,
     * i.e. in the quiet window of the wake-up. */
    psFrame->u32AdcSamples = g_Flow.u32AdcSamples;
    psFrame->bRadioOn = g_Flow.bRadioOn;

    if (hAPduInst != NULL)
    {
        void *pvPayload = PDUM_pvAPduInstanceGetPayload(hAPduInst);
        uint16 u16Size = PDUM_u16APduInstanceGetPayloadSize(hAPduInst);
        if ((pvPayload != NULL) && (u16Size > 0))
        {
            if (u16Size > FLOW_MAX_APS_PAYLOAD)
            {
                u16Size = FLOW_MAX_APS_PAYLOAD;
            }
            memcpy(psFrame->au8Payload, pvPayload, u16Size);
            psFrame->u16PayloadSize = u16Size;
        }
    }
    g_Flow.u32ApsFrames++;
}

PUBLIC ZPS_teStatus zps_eAplAfUnicastDataReq(void *pvApl, PDUM_thAPduInstance hAPduInst,
                                              uint32 u32ClId_DstEp_SrcEp, uint16 u16DestAddr,
                                              uint16 u16SecMd_Radius, uint8 *pu8SeqNum)
{
    (void)pvApl; (void)u16SecMd_Radius; (void)pu8SeqNum;
    vRecordApsFrame(FLOW_APS_UNICAST, u32ClId_DstEp_SrcEp, u16DestAddr, hAPduInst);
    return ZPS_E_SUCCESS;
}

PUBLIC ZPS_teStatus zps_eAplAfBoundDataReq(void *pvApl, PDUM_thAPduInstance hAPduInst,
                                             uint32 u32ClId_SrcEp, uint16 u16SecMd_Radius,
                                             uint8 *pu8SeqNum)
{
    (void)pvApl; (void)u16SecMd_Radius; (void)pu8SeqNum;
    /* The bound request carries the source endpoint only. */
    vRecordApsFrame(FLOW_APS_BOUND, u32ClId_SrcEp, 0xFFFF, hAPduInst);
    return ZPS_E_SUCCESS;
}

PUBLIC ZPS_teStatus zps_eAplAfGroupDataReq(void *pvApl, PDUM_thAPduInstance hAPduInst,
                                            uint32 u32ClId_SrcEp, uint16 u16DstGroupAddr,
                                            uint16 u16SecMd_Radius, uint8 *pu8SeqNum)
{
    (void)pvApl; (void)u16SecMd_Radius; (void)pu8SeqNum;
    vRecordApsFrame(FLOW_APS_GROUP, u32ClId_SrcEp, u16DstGroupAddr, hAPduInst);
    return ZPS_E_SUCCESS;
}

/* The power manager. */
PUBLIC void PWRM_vInit(PWRM_tePowerMode ePowerMode) { (void)ePowerMode; }

/* The activity counter: the number of things that keep the device awake.
 * The firmware compares it with the number of the timers that do not
 * prevent sleep. PWRM_eStartActivity() and PWRM_eFinishActivity() are inline
 * functions of pwrm.h and count it themselves, so only the variable has to
 * be here. */
volatile uint16 s_u16ActivityCounter;

/* The power management itself. On the device it puts the chip into sleep
 * when the activity count allows it. On the host it only walks the wake-up
 * callback list, which is what the ARM library does before it looks at the
 * source of the wake-up: the callbacks run on EVERY wake-up, the timer one
 * and the button one alike. */
PUBLIC void PWRM_vManagePower(void)
{
    uint32 i;
    for (i = 0; i < g_Flow.u32WakeupCallbackCount && i < 4; i++)
    {
        pwrm_tsCallbackDescriptor *psDesc = g_Flow.apsWakeupCallbacks[i];
        if ((psDesc != NULL) && (psDesc->prCallback != NULL))
        {
            psDesc->prCallback();
        }
    }
}

/* The interrupt of the hardware wake-up timer: it tells the power manager
 * that the wake-up came from the timer, and the firmware asks the power
 * manager to run the wake-up callbacks. */
PUBLIC void PWRM_vWakeInterruptCallback(void)
{
    g_Flow.bTimerWakeUp = TRUE;
    /* The timer callback of the firmware: it sets the flag that tells the
     * application that the wake-up was a timer wake-up. */
    if (g_Flow.prWakeTimerCallback != NULL)
    {
        g_Flow.prWakeTimerCallback();
    }
    PWRM_vManagePower();
}

/* The wake-up callback of the application. The firmware registers it with
 * the power manager, and the power manager calls it on every wake-up: the
 * timer wake-up and the button wake-up alike. This is what the ARM library
 * does (the wake-up callback list is walked before the wake source is
 * checked), so the host build does the same. */
PUBLIC void pwrm_vRegisterWakeupCallback(pwrm_tsCallbackDescriptor *psCBDesc)
{
    if (g_Flow.u32WakeupCallbackCount < 4)
    {
        g_Flow.apsWakeupCallbacks[g_Flow.u32WakeupCallbackCount] = psCBDesc;
    }
    g_Flow.u32WakeupCallbackCount++;
}
PUBLIC void pwrm_vRegisterPreSleepCallback(pwrm_tsCallbackDescriptor *psCBDesc) { (void)psCBDesc; }

/* The firmware asks for the next wake-up with the interval in the ticks of
 * the power manager (32768 Hz). The test reads the interval back. */
PUBLIC PWRM_teStatus PWRM_eScheduleActivity(pwrm_tsWakeTimerEvent *psWake,
                                            uint32 u32Ticks,
                                            void (*prCallbackfn)(void))
{
    (void)psWake;
    g_Flow.u32ScheduledTicks = u32Ticks;
    g_Flow.prWakeTimerCallback = prCallbackfn;
    return PWRM_E_OK;
}

/* The timer wake-up callback of the firmware: it tells the application that
 * the wake-up came from the hardware timer. The function itself is the one
 * of app_main.c, which is part of the host build, so only the timer
 * callback it asks for is here. */

/* The tick timer the application never uses directly. */


/* The device type. The WXKG11LM is an end device, and the BDB refuses to
 * steer a coordinator into another network ("Coordinator SHALL NOT attempt
 * to join another nwk"), so this has to say ENDDEVICE. */
PUBLIC ZPS_teZdoDeviceType zps_eAplZdoGetDeviceType(void *pvApl)
{
    (void)pvApl;
    return ZPS_ZDO_DEVICE_ENDDEVICE;
}

/* The number of activities that keep the device awake. The inline
 * functions of pwrm.h count it themselves, so only the variable is here. */
PUBLIC uint16 Flow_u16GetActivityCount(void)
{
    return s_u16ActivityCounter;
}

/* The status of the wake timer of the hardware.
 *
 * The system controller interrupt (isr_system.c) reads this register and
 * calls APP_vOnWakeTimer1() when the wake timer has fired. That is the way
 * a periodic wake-up reaches the firmware: the timer interrupt comes first,
 * and the power manager runs the wake-up callbacks after it.
 */
PUBLIC uint8 u8AHI_WakeTimerFiredStatus(void)
{
    return g_Flow.u8WakeTimerStatus;
}
