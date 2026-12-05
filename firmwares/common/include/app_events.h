#ifndef APP_GENERIC_EVENTS_H_
#define APP_GENERIC_EVENTS_H_

#include <jendefs.h>
#include "app_button_actions.h"

#ifdef DEBUG_EVENTS
#define TRACE_EVENTS TRUE
#else
#define TRACE_EVENTS FALSE
#endif

typedef enum
{
    APP_NO_EVENT,
    APP_WAKE_UP_EVENT,
    APP_RESET_DEVICE_EVENT,
    APP_BUTTON_EVENT,
    APP_JOIN_EVENT,
    // A short press of the side button: the device publishes its battery
    // without touching the network.
    APP_MANUAL_REPORT_EVENT,
} APP_teEventType;

typedef struct
{
    uint8 u8Endpoint;
    teButtonAction eButtonAction;
} APP_tsEventButton;

typedef struct
{
    APP_teEventType eType;
    union
    {
        APP_tsEventButton sButton;
    } uEvent;
} APP_tsEvent;

PUBLIC void APP_vSendWakeUpEvent(void);
PUBLIC void APP_vSendResetDeviceEvent(void);
// Requests the search for a new network. The request is handled from the
// event queue, i.e. outside the BDB callback that asked for it.
PUBLIC void APP_vSendJoinEvent(void);
PUBLIC void APP_vSendButtonEvent(uint8 u8Endpoint, teButtonAction eButtonAction);
// Requests the manual report: the battery is published to the coordinator,
// the network is not touched. Sent on a short press of the side button.
PUBLIC void APP_vSendManualReportEvent(void);
PUBLIC void APP_vProcessEvents(void);

#endif /*APP_GENERIC_EVENTS_H_*/
