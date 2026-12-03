#ifndef APP_POLLING_H
#define APP_POLLING_H

#ifdef DEBUG_POLL
#define TRACE_POLL TRUE
#else
#define TRACE_POLL FALSE
#endif

#define POLL_REGULAR_TIME ZTIMER_TIME_MSEC(1000)
#define POLL_FAST_TIME ZTIMER_TIME_MSEC(200)

/*
 * Bounded polling budgets.
 *
 * The previous implementation kept the result of the last three polls in a
 * 3 bit shift register (u8HasDataToPoll) and compared that register against
 * exact values (0b000 / 0b111) to decide whether to switch to fast polling
 * and whether the device was allowed to sleep. Any confirm history that did
 * not match one of those two exact patterns left the device in a state where
 * neither transition could ever happen: it kept polling once per second and
 * APP_bPollCanBeStopped() never returned TRUE, so the device never slept.
 *
 * The state machine now keeps an explicit attempt counter per mode. Every
 * mode has a bounded number of attempts, so the sleep decision is always
 * reachable, independently of the poll confirm history.
 *
 * The polarity of the poll confirm status is unchanged: u8Status == 0 means
 * that the parent had data for us.
 */
#define POLL_COMMISSIONING_MAX_ATTEMPTS 100
#define POLL_FAST_MAX_ATTEMPTS 3
#define POLL_REGULAR_MAX_ATTEMPTS 3
#define POLL_NO_DATA_DEBOUNCE_COUNT 3

#include <jendefs.h>
#include "zps_apl_af.h"

typedef enum
{
    POLL_COMMISSIONING,
    POLL_REGULAR,
    POLL_FAST,
} tePollMode;

PUBLIC void APP_vStartPolling(tePollMode ePollMode);
PUBLIC bool_t APP_bPollCanBeStopped(void);
PUBLIC void APP_vHandlePollConfirm(ZPS_tsAfPollConfEvent *psAfPollConfirmEvent);

#endif /* APP_POLLING_H */
