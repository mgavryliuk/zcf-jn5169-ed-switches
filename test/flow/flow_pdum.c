/*
 * flow_pdum.c - the APDU/NPDU pools for the host build.
 *
 * The PDUM component ships as part of the ARM static library, but the
 * generated file pdum_gen.c expects the pools and the two init functions to
 * exist. This file provides them, so that the real ZCL code can build and
 * send APDUs.
 *
 * The instance arrays and their storage are NOT defined here: pdum_gen.c
 * already defines them (16 ZDP instances and 15 ZCL instances of 100 bytes
 * each), and this file uses those, exactly like the firmware does.
 *
 * Every semantic here was taken from the ARM library itself
 * (sdk/Components/Library/libPDUM_JN516x.a), disassembled with
 * ba-elf-objdump:
 *
 *   pdum_vAPduInit()      builds the free list: the instances are chained
 *                         through their u16NextAPduInstIdx field, the last
 *                         one points at 0xFFFF, and u16APduIdx holds the
 *                         index of the pool.
 *   PDUM_hAPduAllocateAPduInstance()
 *                         pops the head of the free list, marks the instance
 *                         as busy (0xEEEE) and sets its payload size to 0.
 *   PDUM_eAPduFreeAPduInstance()
 *                         pushes the instance back onto the free list.
 *   PDUM_u16APduGetSize(pool)          -> pool->u16Size  (the CAPACITY)
 *   PDUM_u16APduInstanceGetPayloadSize -> instance->u16Size (the CURRENT size)
 *   PDUM_pvAPduInstanceGetPayload      -> instance->au8Storage
 *   PDUM_thAPduInstanceGetApdu         -> &s_asAPduPool[instance->u16APduIdx]
 *   PDUM_eAPduInstanceSetPayloadSize   -> refuses a size above the capacity
 *   PDUM_u16APduInstanceWriteNBO       -> refuses when pos + size > capacity
 *
 * The NBO format codes are the lowercase ones the SDK uses:
 *   'b' = 1 byte, 'h' = 2 bytes little endian, 'w' = 4 bytes little endian,
 *   'l' = 8 bytes. The value is taken FROM the vararg (not a pointer to it),
 *   which is what the SDK code does: it passes the attribute id and the
 *   attribute type by value.
 *
 * The pools themselves are the ones the PDUM configuration tool generated:
 * 16 ZDP instances of 100 bytes and 15 ZCL instances of 100 bytes, both
 * pools with a capacity of 100 bytes.
 */

#include <jendefs.h>
#include <string.h>

#include "pdum_apl.h"
#include "pdum_nwk.h"
#include "pdum_common.h"

/* The same structures pdum_gen.c uses. */
struct pdum_tsAPdu_tag
{
    struct pdum_tsAPduInstance_tag *psAPduInstances;
    uint16 u16FreeListHeadIdx;
    uint16 u16Size;
    uint16 u16NumInstances;
};

struct pdum_tsAPduInstance_tag
{
    uint8 *au8Storage;
    uint16 u16Size;
    uint16 u16NextAPduInstIdx;
    uint16 u16APduIdx;
};

typedef struct pdum_tsAPduInstance_tag pdum_tsAPduInstance;
typedef struct pdum_tsAPdu_tag pdum_tsAPdu;

/* The instance arrays come from pdum_gen.c: they are the ones the firmware
 * uses, with the same storage and the same pool index. */
extern struct pdum_tsAPduInstance_tag s_asapduZDPInstances[16];
extern struct pdum_tsAPduInstance_tag s_asapduZCLInstances[15];

#define PDUM_APDU_ZDP_INSTANCES 16
#define PDUM_APDU_ZCL_INSTANCES 15

/* The capacity of one APDU instance: 100 bytes, as generated. */
#define PDUM_APDU_CAPACITY 100

/* The end of the free list, as in the ARM library. */
#define PDUM_APDU_LIST_END 0xFFFF

/* The marker of an instance that is in use. */
#define PDUM_APDU_INSTANCE_BUSY 0xEEEE

/* The pools themselves, referenced by pdum_gen.c. The firmware places
 * them with pdum_apdu.S, which puts pdum_apduZDP and pdum_apduZCL at the
 * address of the two entries of this array. Here they are separate objects
 * with the same content, and the free list is kept apart, so that neither
 * of them has to be written to. */
pdum_tsAPdu s_asAPduPool[2] = {
    {
        s_asapduZDPInstances,
        0,
        PDUM_APDU_CAPACITY,
        PDUM_APDU_ZDP_INSTANCES,
    },
    {
        s_asapduZCLInstances,
        0,
        PDUM_APDU_CAPACITY,
        PDUM_APDU_ZCL_INSTANCES,
    },
};

const struct pdum_tsAPdu_tag pdum_apduZDP = {
    s_asapduZDPInstances,
    0,
    PDUM_APDU_CAPACITY,
    PDUM_APDU_ZDP_INSTANCES,
};

const struct pdum_tsAPdu_tag pdum_apduZCL = {
    s_asapduZCLInstances,
    0,
    PDUM_APDU_CAPACITY,
    PDUM_APDU_ZCL_INSTANCES,
};

/* The head of the free list of each pool. It lives here and not in the pool
 * objects, because the pool objects of the firmware are read only. */
PRIVATE uint16 s_au16FreeListHead[2] = { 0, 0 };

/* ------------------------------------------------------------------ */
/* Pool initialisation                                                 */
/* ------------------------------------------------------------------ */

/* The free list of the pool: the instances are chained through their
 * u16NextAPduInstIdx field, exactly as in the ARM library. */
PUBLIC void pdum_vAPduInit(pdum_tsAPdu *asAPduPool, uint16 u16NumAPdus)
{
    uint16 u16Pool;

    for (u16Pool = 0; u16Pool < u16NumAPdus && u16Pool < 2; u16Pool++)
    {
        pdum_tsAPdu *psPool = &asAPduPool[u16Pool];
        uint16 u16Num = psPool->u16NumInstances;
        uint16 i;

        for (i = 0; i < u16Num; i++)
        {
            pdum_tsAPduInstance *psInst = &psPool->psAPduInstances[i];
            psInst->u16Size = 0;
            psInst->u16APduIdx = u16Pool;
            psInst->u16NextAPduInstIdx = (i + 1 < u16Num) ? (uint16)(i + 1)
                                                          : PDUM_APDU_LIST_END;
        }
        psPool->u16FreeListHeadIdx = 0;
        s_au16FreeListHead[u16Pool] = 0;
    }
}

PUBLIC void pdum_vNPduInit(pdum_tsNPdu *psNPduPool, uint16 u16Size)
{
    uint16 i;
    for (i = 0; i < u16Size; i++)
    {
        memset(&psNPduPool[i], 0, sizeof(pdum_tsNPdu));
    }
}

/* ------------------------------------------------------------------ */
/* APDU instances                                                      */
/* ------------------------------------------------------------------ */

/* The pool an APDU handle belongs to, or 0xFF when it is not one of ours.
 * The firmware passes either the pool object (apduZDP / apduZCL) or the
 * entry of s_asAPduPool, so both are recognised. */
PRIVATE uint8 u8PoolIndex(PDUM_thAPdu hAPdu)
{
    if (hAPdu == NULL)
    {
        return 0xFF;
    }
    if (hAPdu == &pdum_apduZDP)
    {
        return 0;
    }
    if (hAPdu == &pdum_apduZCL)
    {
        return 1;
    }
    if (hAPdu == &s_asAPduPool[0])
    {
        return 0;
    }
    if (hAPdu == &s_asAPduPool[1])
    {
        return 1;
    }
    return 0xFF;
}

/* The instances of a pool. */
PRIVATE pdum_tsAPduInstance *psPoolInstances(uint8 u8Pool)
{
    return (u8Pool == 0) ? s_asapduZDPInstances : s_asapduZCLInstances;
}

/* The number of instances of a pool. */
PRIVATE uint16 u16PoolInstanceCount(uint8 u8Pool)
{
    return (u8Pool == 0) ? PDUM_APDU_ZDP_INSTANCES : PDUM_APDU_ZCL_INSTANCES;
}

/* The capacity of the pool the instance belongs to. */
PRIVATE uint16 u16PoolCapacity(pdum_tsAPduInstance *psInst)
{
    if (psInst->u16APduIdx < 2)
    {
        return s_asAPduPool[psInst->u16APduIdx].u16Size;
    }
    return 0;
}

PUBLIC PDUM_thAPduInstance PDUM_hAPduAllocateAPduInstance(PDUM_thAPdu hAPdu)
{
    uint8 u8Pool = u8PoolIndex(hAPdu);
    uint16 u16Head;
    pdum_tsAPduInstance *psInst;
    pdum_tsAPduInstance *psInstances;

    if (u8Pool == 0xFF)
    {
        return NULL;
    }

    u16Head = s_au16FreeListHead[u8Pool];
    if ((u16Head == PDUM_APDU_LIST_END) || (u16Head >= u16PoolInstanceCount(u8Pool)))
    {
        /* No free instance left. */
        return NULL;
    }

    psInstances = psPoolInstances(u8Pool);
    psInst = &psInstances[u16Head];
    s_au16FreeListHead[u8Pool] = psInst->u16NextAPduInstIdx;
    psInst->u16NextAPduInstIdx = PDUM_APDU_INSTANCE_BUSY;
    /* The payload starts empty and grows as the frame is built. */
    psInst->u16Size = 0;
    return psInst;
}

PUBLIC PDUM_teStatus PDUM_eAPduFreeAPduInstance(PDUM_thAPduInstance hAPduInst)
{
    pdum_tsAPduInstance *psInst = (pdum_tsAPduInstance *)hAPduInst;

    if (psInst == NULL)
    {
        return PDUM_E_INVALID_HANDLE;
    }
    if (psInst->u16NextAPduInstIdx != PDUM_APDU_INSTANCE_BUSY)
    {
        /* The instance is already on the free list. */
        return PDUM_E_APDU_INSTANCE_ALREADY_FREE;
    }
    if (psInst->u16APduIdx >= 2)
    {
        return PDUM_E_INTERNAL_ERROR;
    }

    psInst->u16NextAPduInstIdx = s_au16FreeListHead[psInst->u16APduIdx];
    s_au16FreeListHead[psInst->u16APduIdx] = (uint16)(psInst - psPoolInstances(psInst->u16APduIdx));
    psInst->u16Size = 0;
    return PDUM_E_OK;
}

PUBLIC void *PDUM_pvAPduInstanceGetPayload(PDUM_thAPduInstance hAPduInst)
{
    pdum_tsAPduInstance *psInst = (pdum_tsAPduInstance *)hAPduInst;
    return (psInst != NULL) ? psInst->au8Storage : NULL;
}

PUBLIC uint16 PDUM_u16APduInstanceGetPayloadSize(PDUM_thAPduInstance hAPduInst)
{
    pdum_tsAPduInstance *psInst = (pdum_tsAPduInstance *)hAPduInst;
    return (psInst != NULL) ? psInst->u16Size : 0;
}

PUBLIC PDUM_teStatus PDUM_eAPduInstanceSetPayloadSize(PDUM_thAPduInstance hAPduInst, uint16 u16Size)
{
    pdum_tsAPduInstance *psInst = (pdum_tsAPduInstance *)hAPduInst;
    if (psInst == NULL)
    {
        return PDUM_E_INVALID_HANDLE;
    }
    /* The ARM library refuses a size that does not fit into the pool. */
    if (u16Size > u16PoolCapacity(psInst))
    {
        return PDUM_E_APDU_INSTANCE_TOO_BIG;
    }
    psInst->u16Size = u16Size;
    return PDUM_E_OK;
}

PUBLIC PDUM_thAPdu PDUM_thAPduInstanceGetApdu(PDUM_thAPduInstance hAPduInst)
{
    pdum_tsAPduInstance *psInst = (pdum_tsAPduInstance *)hAPduInst;
    if (psInst == NULL)
    {
        return NULL;
    }
    if (psInst->u16APduIdx < 2)
    {
        return &s_asAPduPool[psInst->u16APduIdx];
    }
    return &pdum_apduZCL;
}

/* The capacity of the pool, not of the instance. */
PUBLIC uint16 PDUM_u16APduGetSize(PDUM_thAPdu hAPdu)
{
    const pdum_tsAPdu *psApdu = (const pdum_tsAPdu *)hAPdu;
    return (psApdu != NULL) ? psApdu->u16Size : 0;
}

PUBLIC uint16 PDUM_u16APduInstanceReadNBO(PDUM_thAPduInstance hAPduInst, uint16 u16Pos, const char *szFormat, void *pvStruct)
{
    pdum_tsAPduInstance *psInst = (pdum_tsAPduInstance *)hAPduInst;
    uint16 u16Size;

    if ((psInst == NULL) || (szFormat == NULL) || (pvStruct == NULL))
    {
        return 0;
    }

    switch (szFormat[0])
    {
    case 'b':
        u16Size = 1;
        if ((u16Pos + u16Size) > psInst->u16Size)
        {
            return 0;
        }
        *(uint8 *)pvStruct = psInst->au8Storage[u16Pos];
        break;

    case 'h':
        u16Size = 2;
        if ((u16Pos + u16Size) > psInst->u16Size)
        {
            return 0;
        }
        *(uint16 *)pvStruct = (uint16)((uint16)psInst->au8Storage[u16Pos] |
                                        ((uint16)psInst->au8Storage[u16Pos + 1] << 8));
        break;

    case 'w':
        u16Size = 4;
        if ((u16Pos + u16Size) > psInst->u16Size)
        {
            return 0;
        }
        *(uint32 *)pvStruct = (uint32)psInst->au8Storage[u16Pos] |
                              ((uint32)psInst->au8Storage[u16Pos + 1] << 8) |
                              ((uint32)psInst->au8Storage[u16Pos + 2] << 16) |
                              ((uint32)psInst->au8Storage[u16Pos + 3] << 24);
        break;

    default:
        return 0;
    }
    return u16Size;
}

/* The NBO writer: the ZCL uses it to put the attribute ids and the attribute
 * types into the payload. The formats are the ones the SDK uses, and the
 * values are taken from the varargs by value. */
PUBLIC uint16 PDUM_u16APduInstanceWriteNBO(PDUM_thAPduInstance hAPduInst, uint16 u16Pos, const char *szFormat, ...)
{
    pdum_tsAPduInstance *psInst = (pdum_tsAPduInstance *)hAPduInst;
    va_list args;
    uint16 u16Written = 0;
    uint16 u16Capacity;

    if ((psInst == NULL) || (szFormat == NULL))
    {
        return 0;
    }

    u16Capacity = u16PoolCapacity(psInst);

    va_start(args, szFormat);
    switch (szFormat[0])
    {
    case 'b':
    {
        uint8 u8Value = (uint8)va_arg(args, int);
        u16Written = 1;
        if ((u16Pos + u16Written) <= u16Capacity)
        {
            psInst->au8Storage[u16Pos] = u8Value;
        }
        break;
    }
    case 'h':
    {
        uint16 u16Value = (uint16)va_arg(args, int);
        u16Written = 2;
        if ((u16Pos + u16Written) <= u16Capacity)
        {
            psInst->au8Storage[u16Pos]     = (uint8)(u16Value & 0xFF);
            psInst->au8Storage[u16Pos + 1] = (uint8)((u16Value >> 8) & 0xFF);
        }
        break;
    }
    case 'w':
    {
        uint32 u32Value = va_arg(args, uint32);
        u16Written = 4;
        if ((u16Pos + u16Written) <= u16Capacity)
        {
            psInst->au8Storage[u16Pos]     = (uint8)(u32Value & 0xFF);
            psInst->au8Storage[u16Pos + 1] = (uint8)((u32Value >> 8) & 0xFF);
            psInst->au8Storage[u16Pos + 2] = (uint8)((u32Value >> 16) & 0xFF);
            psInst->au8Storage[u16Pos + 3] = (uint8)((u32Value >> 24) & 0xFF);
        }
        break;
    }
    case 'l':
    {
        uint64 u64Value = va_arg(args, uint64);
        u16Written = 8;
        if ((u16Pos + u16Written) <= u16Capacity)
        {
            uint16 i;
            for (i = 0; i < 8; i++)
            {
                psInst->au8Storage[u16Pos + i] = (uint8)((u64Value >> (8 * i)) & 0xFF);
            }
        }
        break;
    }
    default:
        u16Written = 0;
        break;
    }
    va_end(args);
    return u16Written;
}
