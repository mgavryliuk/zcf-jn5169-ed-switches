#include <jendefs.h>
#include "dbg.h"
#include "pwrm.h"
#include "zps_apl.h"
#include "zps_apl_zdo.h"
#include "zcl_common.h"
#include "ZTimer.h"

#include "app_resources.h"
#include "app_polling.h"

/*
 * Polling state machine.
 *
 * Backport of the JN5189 implementation from zcf-jn5189-ed-switches
 * (commit 356227022e7ccdf8454e0e5419c37ea2fae49e4e) to the JN5169 API.
 *
 * The previous JN5169 implementation kept the result of the last three polls
 * in a 3 bit shift register (u8HasDataToPoll) and compared that register
 * against exact values (0b000 / 0b111) to decide whether to switch to fast
 * polling and whether the device was allowed to sleep. Any confirm history
 * that did not match one of those two exact patterns left the device in a
 * state where neither transition could ever happen: the register stayed
 * non-zero, APP_bPollCanBeStopped() never returned TRUE and the device kept
 * polling once per second forever instead of going back to sleep.
 *
 * The state machine below keeps an explicit attempt counter per mode. Every
 * mode has a bounded number of attempts, so the sleep decision is always
 * reachable, independently of the poll confirm history.
 *
 * The polarity of the poll confirm status is unchanged: u8Status == 0 means
 * that the parent had data for us.
 */

PRIVATE tePollMode ePollMode;
PRIVATE uint8 u8PollAttempts;
PRIVATE uint8 u8NoDataConfirmCount;

PRIVATE uint32 u32PollInterval(void);
PRIVATE void APP_vScheduleNextPoll(void);

/****************************************************************************
 *
 * NAME: u32PollInterval
 *
 * DESCRIPTION:
 * Returns the polling interval of the current mode.
 *
 * PARAMETERS: None
 *
 * RETURNS: uint32 - polling interval in milliseconds
 *
 ***************************************************************************/
PRIVATE uint32 u32PollInterval(void)
{
    if (ePollMode == POLL_REGULAR)
    {
        return POLL_REGULAR_TIME;
    }

    return POLL_FAST_TIME;
}

/****************************************************************************
 *
 * NAME: APP_vScheduleNextPoll
 *
 * DESCRIPTION:
 * Arms the poll timer with the interval of the current mode.
 *
 * PARAMETERS: None
 *
 * RETURNS: None
 *
 ***************************************************************************/
PRIVATE void APP_vScheduleNextPoll(void)
{
    ZTIMER_eStart(u8TimerPoll, u32PollInterval());
}

/****************************************************************************
 *
 * NAME: APP_vStartPolling
 *
 * DESCRIPTION:
 * Starts polling in the given mode. The first poll request is sent
 * immediately, the following ones are issued by the poll timer.
 *
 * PARAMETERS:
 * tePollMode eNewPollMode - mode to start polling in
 *
 * RETURNS: None
 *
 ***************************************************************************/
PUBLIC void APP_vStartPolling(tePollMode eNewPollMode)
{
    ePollMode = eNewPollMode;
    u8PollAttempts = 0;
    u8NoDataConfirmCount = 0;

    DBG_vPrintf(TRACE_POLL, "POLL: Start Polling. MODE: %d\n", ePollMode);

    ZPS_eAplZdoPoll();

    ZTIMER_eStop(u8TimerPoll);
    APP_vScheduleNextPoll();
}

/****************************************************************************
 *
 * NAME: APP_bPollCanBeStopped
 *
 * DESCRIPTION:
 * Returns whether the device is allowed to go back to sleep. Polling may only
 * be stopped in regular mode, once the regular polling budget has been used
 * up. The budget is independent of the poll confirm history, so the device
 * always reaches this state.
 *
 * PARAMETERS: None
 *
 * RETURNS: bool_t - TRUE if polling can be stopped
 *
 ***************************************************************************/
PUBLIC bool_t APP_bPollCanBeStopped(void)
{
    return (ePollMode == POLL_REGULAR) && (u8PollAttempts >= POLL_REGULAR_MAX_ATTEMPTS);
}

/****************************************************************************
 *
 * NAME: APP_vHandlePollConfirm
 *
 * DESCRIPTION:
 * Handles the poll confirm event. A confirm with status 0 means that the
 * parent had data for us, any other status means that it had nothing.
 * A data confirm switches regular polling to fast polling, so that queued
 * data is drained quickly. While data keeps arriving the fast polling budget
 * is restarted.
 *
 * PARAMETERS:
 * ZPS_tsAfPollConfEvent *psAfPollConfirmEvent - poll confirm event
 *
 * RETURNS: None
 *
 ***************************************************************************/
PUBLIC void APP_vHandlePollConfirm(ZPS_tsAfPollConfEvent *psAfPollConfirmEvent)
{
    if (psAfPollConfirmEvent->u8Status != 0)
    {
        if (u8NoDataConfirmCount < 255)
        {
            u8NoDataConfirmCount++;
        }
        return;
    }

    u8NoDataConfirmCount = 0;

    if (ePollMode == POLL_COMMISSIONING)
    {
        /* Still commissioning, the commissioning budget decides when the
         * fast polling phase starts. */
        return;
    }

    if (ePollMode != POLL_FAST)
    {
        DBG_vPrintf(TRACE_POLL, "POLL: Switching to POLL_FAST mode\n");
        ePollMode = POLL_FAST;
        u8PollAttempts = 0;
        u8NoDataConfirmCount = 0;
        APP_vScheduleNextPoll();
    }
    else
    {
        /* More data may still be pending, keep the fast polling phase alive. */
        u8PollAttempts = 0;
    }
}

/****************************************************************************
 *
 * NAME: APP_cbTimerPoll
 *
 * DESCRIPTION:
 * Poll timer callback. Sends the next poll request and performs the mode
 * transitions. Every mode has a bounded number of attempts, so the machine
 * always progresses and never stays in a state without a defined exit.
 *
 * PARAMETERS:
 * void *pvParam - unused
 *
 * RETURNS: None
 *
 ***************************************************************************/
PUBLIC void APP_cbTimerPoll(void *pvParam)
{
    ZPS_eAplZdoPoll();

    if (u8PollAttempts < 255)
    {
        u8PollAttempts++;
    }

    switch (ePollMode)
    {
    case POLL_COMMISSIONING:
        DBG_vPrintf(TRACE_POLL, "POLL: Commissioning mode. Attempts: %d\n", u8PollAttempts);
        if (u8PollAttempts >= POLL_COMMISSIONING_MAX_ATTEMPTS)
        {
            DBG_vPrintf(TRACE_POLL, "POLL: Changing poll state to POLL_FAST\n");
            ePollMode = POLL_FAST;
            u8PollAttempts = 0;
        }
        break;

    case POLL_REGULAR:
        DBG_vPrintf(TRACE_POLL, "POLL: Regular mode. Attempts: %d\n", u8PollAttempts);
        break;

    case POLL_FAST:
        DBG_vPrintf(TRACE_POLL, "POLL: Fast mode. Attempts: %d\n", u8PollAttempts);
        if ((u8NoDataConfirmCount >= POLL_NO_DATA_DEBOUNCE_COUNT) || (u8PollAttempts >= POLL_FAST_MAX_ATTEMPTS))
        {
            DBG_vPrintf(TRACE_POLL, "POLL: Switching to POLL_REGULAR mode\n");
            ePollMode = POLL_REGULAR;
            u8PollAttempts = 0;
            u8NoDataConfirmCount = 0;
        }
        break;

    default:
        break;
    }

    APP_vScheduleNextPoll();
}
