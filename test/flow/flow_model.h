/*
 * flow_model.h - the environment the real application code runs in on the host.
 *
 * The Zigbee stack (libSDK.a) is ARM code, so it cannot be linked here.
 * This header describes the model that replaces it: a PDM store, a scripted
 * network and a small set of counters the test reads to decide whether the
 * flow reached a terminal state or started to loop.
 *
 * The application sources are the real production sources. Only the
 * environment around them is modelled.
 */

#ifndef FLOW_MODEL_H
#define FLOW_MODEL_H

#include <stdint.h>

/* The descriptor of a power manager callback: the firmware registers its
 * wake-up callback with it, and the power manager calls it on every
 * wake-up. The header is the SDK one, so that the descriptor the firmware
 * passes is the type the model expects. */
#include "pwrm.h"

/* PDM record ids used by the application */
#define FLOW_PDM_ID_NODE_STATE     0x8
#define FLOW_PDM_ID_CONFIGURATION  0x9
#define FLOW_PDM_ID_FORMAT         0xA

/* The exit code the harness uses when the application asks for a software
 * reset. On the device the chip restarts and every static variable starts
 * from zero again, so the harness ends the process instead. */
#define FLOW_EXIT_REBOOT 42

/* What the stack answers when the application asks to leave. */
typedef enum
{
    FLOW_LEAVE_OK = 0,       /* the request is accepted and later confirmed */
    FLOW_LEAVE_FAIL,         /* the request is refused outright              */
    FLOW_LEAVE_NO_CONFIRM,   /* accepted, but the confirmation never comes  */
    FLOW_LEAVE_MANY,         /* the stack takes every leave request        */
} teFlowLeaveMode;

/* The APS frames the application handed to the stack, in the order they were
 * handed over. This is what proves the ORDER of the frames on the air: the
 * battery report must go out BEFORE the action frame. */
#define FLOW_MAX_APS_FRAMES 32
#define FLOW_MAX_APS_PAYLOAD 32

/* How the frame was sent. */
#define FLOW_APS_UNICAST 0
#define FLOW_APS_BOUND   1
#define FLOW_APS_GROUP   2

typedef struct
{
    uint16_t u16ClusterId;
    uint8_t u8DstEndpoint;
    uint8_t u8SrcEndpoint;
    uint16_t u16DestAddr;
    uint8_t u8Mode;
    uint16_t u16PayloadSize;
    uint8_t au8Payload[FLOW_MAX_APS_PAYLOAD];
    /* How many ADC conversions had been started when this frame was handed
     * over to the stack, and whether the radio was already restored. The
     * battery frame must be measured in the quiet window, i.e. before the
     * radio was restored: that is what these two fields prove. */
    uint32_t u32AdcSamples;
    uint8_t bRadioOn;
} tsFlowApsFrame;

/* The power manager's activity timer: the test lets it expire. */
void Flow_vExpireWakeTimer(void);
uint32 Flow_u32GetWakeTimerDelayMs(void);

#define FLOW_MAX_ADC_SEQUENCE 8

/* A scripted sequence of ADC readings: one of them can be an outlier. */
void Flow_vSetAdcSequence(const uint16 *pu16Values, uint8 u8Count);

/* What the BDB reports for a steering attempt. */
typedef enum
{
    FLOW_STEER_OK = 0,        /* NWK_STEERING_SUCCESS                        */
    FLOW_STEER_NO_NETWORK,    /* NO_NETWORK - a terminal failure            */
    FLOW_STEER_SILENT,        /* the attempt never reports anything        */
    FLOW_STEER_REJECT,        /* the start call itself is refused           */
    FLOW_STEER_JOIN_FAILURE,  /* NWK_JOIN_FAILURE - the network rejects us */
} teFlowSteerMode;

typedef struct
{
    /* --- PDM contents ---------------------------------------------------- */
    uint8_t u8PdmHasNodeState;
    uint8_t u8NodeState;
    uint8_t u8PdmHasConfig;
    uint8_t u8ConfigMode;
    uint8_t u8ConfigPreventReset;
    uint8_t u8PdmHasFormat;
    uint32_t u32Format;
    uint8_t bPdmSaveFails;      /* PDM_eSaveRecordData() fails              */
    uint8_t bPdmReadFails;      /* PDM_eReadDataFromRecord() fails          */
    uint8_t bPdmFull;           /* every save reports PDM_E_STATUS_PDM_FULL */

    /* --- scripted stack -------------------------------------------------- */
    teFlowLeaveMode eLeaveMode;
    teFlowSteerMode eSteerMode;

    /* --- what the application asked the stack to do ----------------------- */
    uint32_t u32LeaveRequests;
    uint32_t u32RejoinRequests;
    uint32_t u32SteerRequests;
    uint32_t u32SwResets;
    uint32_t u32KeepAlives;
    uint32_t u32Polls;
    uint32_t u32OnOffCommands;
    uint32_t u32Reports;
    uint32_t u32BatteryReports;
    uint32_t u32PollingStarts;
    uint32_t u32NetworkUps;
    uint32_t u32Blinks;
    uint32_t u32ConfigResets;
    uint32_t u32NodeStateSaves;
    uint32_t u32JoinRequests;
    /* A leave is on its way to the coordinator. */
    uint8_t bLeaveInFlight;

    /* --- the APS frames the application sent, in order ------------------- */
    /* The frames are recorded in the order they were handed to the stack.
     * This is what the battery-before-action ordering is checked against. */
    uint32_t u32ApsFrames;
    tsFlowApsFrame sApsFrames[FLOW_MAX_APS_FRAMES];

    /* --- the ADC ------------------------------------------------------- */
    /* How many times the analogue domain was switched on, how many
     * conversions were started and how many results were read. The battery
     * measurement must cost exactly two conversions and one enable. */
    uint32_t u32AdcEnables;
    uint32_t u32AdcSamples;
    uint32_t u32AdcReads;
    /* How many conversions were started while the radio was already
     * restored. This must stay 0: the battery has to be measured in the
     * quiet window of the wake-up, before the first transmission. */
    uint32_t u32AdcSamplesWhileRadioOn;
    /* The radio is off while the device sleeps and is restored by
     * vMAC_RestoreSettings() in the wake-up callback. */
    uint8_t bRadioOn;
    /* The value the ADC returns. It is a 10 bit reading of VDD1 through the
     * 0.666 divider: 3000 mV on the rail is about 870 in the ADC. */
    uint16_t u16AdcValue;
    /* A scripted sequence of ADC readings, for the median test. */
    uint16_t au16AdcSequence[8];
    uint8_t u8AdcSequenceCount;
    uint8_t u8AdcSequenceIndex;   /* the ADC reading, 3000 by default */

    /* --- the power manager ---------------------------------------------- */
    /* The interval the firmware scheduled for the next wake-up, in the
     * ticks the power manager uses (32768 Hz). 4 h = 460 800 000 ticks. */
    uint32_t u32ScheduledTicks;
    /* The callback the firmware registered for the wake-up timer: it is
     * the one that tells the application that the wake-up was a timer
     * wake-up and not a button wake-up. */
    void (*prWakeTimerCallback)(void);
    /* The number of times the wake-up callback was registered. */
    uint32_t u32WakeupCallbacks;
    /* The wake-up callbacks the firmware registered, in the order they were
     * registered. The power manager calls them on every wake-up. */
    pwrm_tsCallbackDescriptor *apsWakeupCallbacks[4];
    uint32_t u32WakeupCallbackCount;
    /* TRUE when the last wake-up came from the hardware wake-up timer. The
     * firmware consumes it once, in the wake-up event handler. */
    uint8_t bTimerWakeUp;
    /* The status register of the wake timer and of the DIO interrupts. */
    uint8_t u8WakeTimerStatus;
    uint32_t u32DioInterruptStatus;

    /* --- the real BDB state machine --------------------------------------- */
    /* How many times the BDB asked the stack to scan a channel, and which
     * channels it scanned. This is what the energy cost of one steering
     * pass is made of. */
    uint32_t u32Scans;
    uint32_t u32ScannedChannels[40];
    uint32_t u32ScanCount;
    /* How many times the BDB tried to join a network, and how many of the
     * attempts failed. */
    uint32_t u32JoinAttempts;
    uint32_t u32JoinFailures;
    /* The networks the scan finds. */
    uint8_t u8NumNetworks;
    uint8_t u8NetworksPermitJoin;
    /* The join is refused this many times before it succeeds. */
    uint32_t u32JoinRefusals;
    /* The device type the stack reports: 0 = end device. */
    uint8_t u8DeviceType;
} teFlowModel;

extern teFlowModel g_Flow;

/* Set when the application asks for a software reset. The test uses it to
 * re-run the boot sequence with the PDM contents intact. */
extern int g_FlowRebootRequested;

/* The DIO level the button scanner sees: bit 0 is the side (reset) button,
 * bit 16 the main button. Both are active low. */
extern uint32_t g_FlowDioInput;

/* The node state the application last stored, for the test to check. */
uint8_t Flow_u8GetPdmNodeState(void);

/* PDM contents the test can inspect and pre-set before the boot. */
uint8_t Flow_u8GetPdmHasNodeState(void);
uint8_t Flow_u8GetPdmNodeStateValue(void);
void Flow_vSetPdmNodeState(uint8_t u8Has, uint8_t u8State);
void Flow_vSetPdmConfig(uint8_t u8Has, uint8_t u8Mode, uint8_t u8PreventReset);
void Flow_vSetPdmFormat(uint8_t u8Has, uint32_t u32Format);

/* The file that holds the PDM contents between the runs. It is what
 * survives the power cycle, the way the EEPROM survives it on the device. */
void Flow_vSetPdmFile(const char *pcszPath);

/* The settings as they are stored, so that the test can check that they
 * survived the reset. */
uint8_t Flow_u8GetPdmConfigMode(void);
uint8_t Flow_u8GetPdmConfigPreventReset(void);
uint8_t Flow_u8GetPdmHasConfig(void);
uint32_t Flow_u32GetPdmFormat(void);

/* The NIB of the modelled network. */
void *Flow_pvGetNwkNib(void);

/* The leave was confirmed: the stack is ready for the next one. */
void Flow_vLeaveConfirmed(void);

/* The networks the scan finds. The count 0 means: nothing is found. */
void Flow_vSetScanNetworks(uint8_t u8Count, uint8_t u8PermitJoin);

/* The node descriptor response of the trust centre: the status and whether
 * the trust centre is an r21 one. */
void Flow_vSetNodeDescResponse(uint8_t u8Status, uint8_t u8R21);

#endif /* FLOW_MODEL_H */
