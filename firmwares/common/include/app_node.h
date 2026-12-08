#ifndef APP_NODE_H
#define APP_NODE_H

#ifdef DEBUG_NODE
#define TRACE_NODE TRUE
#else
#define TRACE_NODE FALSE
#endif

#define PDM_ID_APP_END_DEVICE 0x8

#include <jendefs.h>
#include "bdb_api.h"

typedef enum
{
    E_NO_NETWORK,
    E_JOINED,
    E_JOINING,
    // The application has reset the network on the user's request and the
    // device still has to find and join a new network. The state lives in
    // PDM, so it survives the reboot that follows the reset.
    E_JOIN_REQUESTED
} teNodeState;

PUBLIC void APP_vInitialiseNode(void);
PUBLIC bool_t bNodeJoined(void);
PUBLIC teNodeState eGetNodeState(void);
PUBLIC void APP_vBdbCallback(BDB_tsBdbEvent *psBdbEvent);
PUBLIC void APP_vResetNetworkRecords(void);
// Reset the network records only (the button mode and the reset protection
// stay untouched) and remember that a new network has to be searched for
// after the next reboot.
PUBLIC void APP_vResetNetworkRecordsAndRequestJoin(void);
PUBLIC void APP_vFactoryResetRecords(void);
// The application asked the stack to leave the network. The leave
// confirmation arrives asynchronously, so this flag tells the leave handler
// that the leave was the user's wish and not a removal done by the
// coordinator.
PUBLIC void APP_vNotifyLeaveRequested(void);
// The leave is over, whatever its result: a new leave request can be sent.
PUBLIC void APP_vNotifyLeaveCompleted(void);
// The stack refused the request: this request is not on its way. A leave
// that is still running in the stack is kept.
PUBLIC void APP_vNotifyLeaveRequestRefused(void);
// The device woke up: a leave that was requested before this wake-up was
// never confirmed.
PUBLIC void APP_vNotifyWakeUp(void);
// TRUE if a leave request may be sent now. A leave that is on its way is
// not repeated; a leave that was never confirmed is given up.
PUBLIC bool_t APP_bLeaveRequestAllowed(void);
// TRUE while a leave of the application is still on its way and not
// confirmed.
PUBLIC bool_t APP_bLeaveOutstanding(void);
// The coordinator stopped acknowledging the battery reports: try to rejoin.
// Two attempts are made automatically; after that the rejoin waits for the
// user to press the main button.
PUBLIC void APP_vRequestRejoinAfterReportFailures(void);
// The main button was pressed: if the automatic rejoins failed, try again
// now, while the user is there.
PUBLIC void APP_vRejoinOnButtonPress(void);

#endif /* APP_NODE_H */
