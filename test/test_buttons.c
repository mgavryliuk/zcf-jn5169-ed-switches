/*
 * Host test for the JN5169 button scanner.
 *
 * It links against the REAL firmware sources of the experimental tree
 * (firmwares/common/src/app_buttons.c and firmwares/WXKG11LM/device_config.c)
 * using stub SDK headers, so it exercises the shipped implementation and not
 * a re-implementation.
 *
 * The test drives the DIO input and the 10 ms scan timer by hand and records
 * every action the scanner reports.
 *
 * Checks:
 *   B1  a short press of the MAIN button (< 400 ms) reports the toggle
 *       action of the toggle mode
 *   B2  a press of the MAIN button in momentary mode reports PRESSED on the
 *       press and RELEASED on the release
 *   B3  a press of the MAIN button in multistate mode reports SINGLE_CLICK
 *       400 ms after the release
 *   B4  a double click reports DOUBLE_CLICK and not SINGLE_CLICK
 *   B5  a triple click reports TRIPLE_CLICK and not DOUBLE_CLICK
 *   B6  a long press (> 700 ms) reports LONG_PRESSED, and the release
 *       reports LONG_RELEASED
 *   B7  the SIDE (reset) button reports the reset event only after 5 s of
 *       holding; a shorter hold reports nothing
 *   B8  the SIDE button held while the scan starts (power applied with the
 *       button held) reaches the 5 s threshold and reports exactly one reset
 *   B9  the SIDE button and the MAIN button do not interfere: holding the
 *       side button never produces a main-button action
 *  B10  the mode is read from the configuration cluster on every press, so a
 *       mode change takes effect on the next press
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "jendefs.h"
#include "zcl.h"
#include "ConfigurationCluster.h"
#include "app_buttons.h"
#include "app_resources.h"
#include "app_button_actions.h"
#include "app_events.h"
#include "app_led.h"
#include "device_config.h"

/* ------------------------------------------------------------------ stubs */

int g_dbgEnabled = 0;
uint8 g_u8TimerState[8];

uint32 g_u32DioState = 0;

/* timers owned by the application */
uint8 u8TimerLedBlink = 0;
uint8 u8TimerButtonScan = 1;
uint8 u8TimerPoll = 2;
uint8 u8TimerZclTick = 3;

/* recorded actions */
teButtonAction g_Action[64];
uint8 g_u8ActionCount = 0;
int g_iResetEvents = 0;
int g_iLedBlinks = 0;

/* the configuration cluster the scanner reads the button mode from */
static tsCLD_Configuration sConfig;
static tsZCL_ClusterInstance sClusterInstance;
static teCLD_ButtonMode g_eForcedMode;
static bool_t g_bForceMode = FALSE;

ZTIMER_teStatus ZTIMER_eStart(uint8 u8TimerIndex, uint32 u32Time)
{
    (void)u32Time;
    g_u8TimerState[u8TimerIndex] = E_ZTIMER_STATE_RUNNING;
    return E_ZTIMER_OK;
}

ZTIMER_teStatus ZTIMER_eStop(uint8 u8TimerIndex)
{
    g_u8TimerState[u8TimerIndex] = E_ZTIMER_STATE_STOPPED;
    return E_ZTIMER_OK;
}

ZTIMER_teState ZTIMER_eGetState(uint8 u8TimerIndex)
{
    return (ZTIMER_teState)g_u8TimerState[u8TimerIndex];
}

void vAHI_DioSetDirection(uint32 u32Inputs, uint32 u32Outputs)
{
    (void)u32Inputs;
    (void)u32Outputs;
}

void vAHI_DioSetPullup(uint32 u32On, uint32 u32Off)
{
    (void)u32On;
    (void)u32Off;
}

void vAHI_DioInterruptEdge(uint32 u32Rising, uint32 u32Falling)
{
    (void)u32Rising;
    (void)u32Falling;
}

void vAHI_DioInterruptEnable(uint32 u32Enable, uint32 u32Disable)
{
    (void)u32Enable;
    (void)u32Disable;
}

uint32 u32AHI_DioInterruptStatus(void)
{
    return 0;
}

uint32 u32AHI_DioReadInput(void)
{
    return g_u32DioState;
}

teZCL_Status eZCL_SearchForClusterEntry(uint8 u8Endpoint, uint16 u16ClusterId,
                                        bool bAuthenticated, tsZCL_ClusterInstance **psClusterInstance)
{
    (void)u8Endpoint;
    (void)u16ClusterId;
    (void)bAuthenticated;
    sClusterInstance.pvEndPointSharedStructPtr = &sConfig;
    *psClusterInstance = &sClusterInstance;
    return E_ZCL_SUCCESS;
}

/* the app layer under test reports its actions through these two calls */
void APP_vSendButtonEvent(uint8 u8Endpoint, teButtonAction eButtonAction)
{
    (void)u8Endpoint;
    if (g_u8ActionCount < 64)
    {
        g_Action[g_u8ActionCount] = eButtonAction;
        g_u8ActionCount++;
    }
}

void APP_vSendResetDeviceEvent(void)
{
    g_iResetEvents++;
}

void APP_vBlinkLed(uint32 u32LedMask, uint8 u8BlinkCount)
{
    (void)u32LedMask;
    (void)u8BlinkCount;
    g_iLedBlinks++;
}

/* ------------------------------------------------------------------ helpers */

static const char *szActionName(teButtonAction eAction)
{
    switch (eAction)
    {
        case BUTTON_TOGGLE_ACTION:            return "TOGGLE";
        case BUTTON_MOMENTRAY_PRESSED_ACTION: return "MOM_PRESSED";
        case BUTTON_MOMENTARY_RELEASED_ACTION: return "MOM_RELEASED";
        case BUTTON_SINGLE_CLICK_ACTION:      return "SINGLE_CLICK";
        case BUTTON_DOUBLE_CLICK_ACTION:      return "DOUBLE_CLICK";
        case BUTTON_TRIPLE_CLICK_ACTION:      return "TRIPLE_CLICK";
        case BUTTON_LONG_PRESSED_ACTION:      return "LONG_PRESSED";
        case BUTTON_LONG_RELEASED_ACTION:     return "LONG_RELEASED";
        default:                              return "NONE";
    }
}

static void vResetRecorder(void)
{
    memset(g_Action, 0, sizeof(g_Action));
    g_u8ActionCount = 0;
    g_iResetEvents = 0;
    g_iLedBlinks = 0;
}

static void vSetMode(teCLD_ButtonMode eMode)
{
    sConfig.eButtonMode = (zenum8)eMode;
    sConfig.bPreventReset = FALSE;
}

static void vSetForcedMode(teCLD_ButtonMode eMode)
{
    g_eForcedMode = eMode;
    g_bForceMode = TRUE;
}

static void vClearForcedMode(void)
{
    g_bForceMode = FALSE;
}

/* one 10 ms scan tick with the given DIO level */
static void vScanTick(uint32 u32Dio)
{
    g_u32DioState = u32Dio;
    APP_cbTimerButtonScan(NULL);
}

static void vScanCycles(uint32 u32Dio, int iCycles)
{
    int i;
    for (i = 0; i < iCycles; i++)
    {
        vScanTick(u32Dio);
    }
}

/* the DIO level with the given button pressed (buttons are active low) */
static uint32 u32DioWithMainPressed(void)
{
    return g_u32DioState & ~BTN_MASK;
}

static uint32 u32DioWithSidePressed(void)
{
    return g_u32DioState & ~BTN_RESET_MASK;
}

static int iCountAction(teButtonAction eAction)
{
    int i;
    int iCount = 0;
    for (i = 0; i < g_u8ActionCount; i++)
    {
        if (g_Action[i] == eAction)
        {
            iCount++;
        }
    }
    return iCount;
}


/* Releases the side button, then holds it and returns the number of the
   scan sample on which the reset event is sent (-1 if it never comes). */
static int iFindFirstResetSample(void)
{
    int i;
    /* release first, so the counter is reset */
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 20);

    vResetRecorder();
    g_u32DioState = BTN_MASK;
    for (i = 1; i <= 700; i++)
    {
        vScanCycles(g_u32DioState, 1);
        if (g_iResetEvents > 0)
        {
            return i;
        }
    }
    return -1;
}

static int iFailures = 0;

static void vCheck(const char *pszName, bool bOk, const char *pszDetail)
{
    printf("  %-6s %-9s %s\n", bOk ? "PASS" : "FAIL", pszName, pszDetail);
    if (!bOk)
    {
        iFailures++;
    }
}

/* ------------------------------------------------------------------ checks */

static void vTestB1_ShortPressToggleMode(void)
{
    printf("B1  short press of the main button in toggle mode\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_TOGGLE);
    vClearForcedMode();

    /* the buttons are pulled up, so an idle level has both bits set */
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* press for 100 ms, release for 500 ms */
    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 50);

    char szDetail[128];
    snprintf(szDetail, sizeof(szDetail), "actions=%d (%s), resets=%d",
             g_u8ActionCount, g_u8ActionCount ? szActionName(g_Action[0]) : "-", g_iResetEvents);
    vCheck("B1", g_u8ActionCount == 1 && g_Action[0] == BUTTON_TOGGLE_ACTION && g_iResetEvents == 0, szDetail);
}

static void vTestB2_MomentaryMode(void)
{
    printf("B2  press of the main button in momentary mode\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_MOMENTARY_ON_OFF);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 50);

    char szDetail[160];
    snprintf(szDetail, sizeof(szDetail), "actions=%d [", g_u8ActionCount);
    int i;
    for (i = 0; i < g_u8ActionCount; i++)
    {
        snprintf(szDetail + strlen(szDetail), sizeof(szDetail) - strlen(szDetail), "%s%s",
                 i ? "," : "", szActionName(g_Action[i]));
    }
    snprintf(szDetail + strlen(szDetail), sizeof(szDetail) - strlen(szDetail), "]");

    vCheck("B2",
           iCountAction(BUTTON_MOMENTRAY_PRESSED_ACTION) == 1 &&
           iCountAction(BUTTON_MOMENTARY_RELEASED_ACTION) == 1 &&
           iCountAction(BUTTON_TOGGLE_ACTION) == 0,
           szDetail);
}

static void vTestB3_SingleClickMultistate(void)
{
    printf("B3  single click in multistate mode\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_MULTISTATE_INPUT);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* press 100 ms, release; the action must be reported 400 ms after the
       release, so nothing may be reported yet */
    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 10);

    int iEarly = g_u8ActionCount;

    vScanCycles(BTN_MASK | BTN_RESET_MASK, 40);

    char szDetail[160];
    snprintf(szDetail, sizeof(szDetail), "early=%d total=%d (%s)",
             iEarly, g_u8ActionCount, g_u8ActionCount ? szActionName(g_Action[0]) : "-");
    vCheck("B3",
           iEarly == 0 &&
           g_u8ActionCount == 1 &&
           g_Action[0] == BUTTON_SINGLE_CLICK_ACTION,
           szDetail);
}

static void vTestB4_DoubleClick(void)
{
    printf("B4  double click in multistate mode\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_MULTISTATE_INPUT);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* two clicks, each 100 ms, the gap is 100 ms (inside the 400 ms window) */
    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 10);
    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 60);

    char szDetail[160];
    snprintf(szDetail, sizeof(szDetail), "actions=%d single=%d double=%d triple=%d",
             g_u8ActionCount,
             iCountAction(BUTTON_SINGLE_CLICK_ACTION),
             iCountAction(BUTTON_DOUBLE_CLICK_ACTION),
             iCountAction(BUTTON_TRIPLE_CLICK_ACTION));
    vCheck("B4",
           iCountAction(BUTTON_DOUBLE_CLICK_ACTION) == 1 &&
           iCountAction(BUTTON_SINGLE_CLICK_ACTION) == 0 &&
           iCountAction(BUTTON_TRIPLE_CLICK_ACTION) == 0,
           szDetail);
}

static void vTestB5_TripleClick(void)
{
    printf("B5  triple click in multistate mode\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_MULTISTATE_INPUT);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 10);
    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 10);
    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 60);

    char szDetail[160];
    snprintf(szDetail, sizeof(szDetail), "actions=%d single=%d double=%d triple=%d",
             g_u8ActionCount,
             iCountAction(BUTTON_SINGLE_CLICK_ACTION),
             iCountAction(BUTTON_DOUBLE_CLICK_ACTION),
             iCountAction(BUTTON_TRIPLE_CLICK_ACTION));
    vCheck("B5",
           iCountAction(BUTTON_TRIPLE_CLICK_ACTION) == 1 &&
           iCountAction(BUTTON_DOUBLE_CLICK_ACTION) == 0 &&
           iCountAction(BUTTON_SINGLE_CLICK_ACTION) == 0,
           szDetail);
}

static void vTestB6_LongPress(void)
{
    printf("B6  long press in multistate mode\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_MULTISTATE_INPUT);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* hold for 1 s */
    vScanCycles(u32DioWithMainPressed(), 100);

    int iWhileHeld = g_u8ActionCount;
    int iLongPressed = iCountAction(BUTTON_LONG_PRESSED_ACTION);

    vScanCycles(BTN_MASK | BTN_RESET_MASK, 60);

    char szDetail[200];
    snprintf(szDetail, sizeof(szDetail), "whileHeld=%d longPressed=%d longReleased=%d single=%d",
             iWhileHeld, iLongPressed,
             iCountAction(BUTTON_LONG_RELEASED_ACTION),
             iCountAction(BUTTON_SINGLE_CLICK_ACTION));
    vCheck("B6",
           iLongPressed == 1 &&
           iCountAction(BUTTON_LONG_RELEASED_ACTION) == 1 &&
           iCountAction(BUTTON_SINGLE_CLICK_ACTION) == 0,
           szDetail);
}

static void vTestB7_SideButtonShortHold(void)
{
    printf("B7  short hold of the side button\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_TOGGLE);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* hold the side button for 2 s and release it */
    vScanCycles(u32DioWithSidePressed(), 200);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 50);

    char szDetail[128];
    snprintf(szDetail, sizeof(szDetail), "resets=%d mainActions=%d", g_iResetEvents, g_u8ActionCount);
    vCheck("B7", g_iResetEvents == 0 && g_u8ActionCount == 0, szDetail);
}

static void vTestB8_SideButtonHeldAtPowerOn(void)
{
    printf("B8  side button held while the scan starts (power applied)\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_TOGGLE);

    /* the level is already "pressed" on the very first scan tick */
    g_u32DioState = BTN_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* keep it held: the reset must fire exactly once, at 5 s */
    vScanCycles(g_u32DioState, 700);

    char szDetail[160];
    snprintf(szDetail, sizeof(szDetail), "resets=%d after 7 s of holding, mainActions=%d",
             g_iResetEvents, g_u8ActionCount);
    vCheck("B8", g_iResetEvents == 1 && g_u8ActionCount == 0, szDetail);

    /* The exact threshold of a FRESH hold.
       The debounce needs 3 samples before the button counts as pressed, and
       only then the counter starts to run, so the reset is sent on the
       502nd sample (3 + 500 - 1). The counter is reset only on a release. */
    int iFirstResetAt = iFindFirstResetSample();

    char szDetail2[160];
    snprintf(szDetail2, sizeof(szDetail2), "first reset on sample %d (3 debounce + 500 counted)", iFirstResetAt);
    vCheck("B8b", iFirstResetAt == 502, szDetail2);

    /* holding longer must not produce a second reset: the counter is
       compared with ==, so it fires exactly once per hold */
    vScanCycles(g_u32DioState, 600);
    char szDetail3[160];
    snprintf(szDetail3, sizeof(szDetail3), "600 more cycles held: resets=%d", g_iResetEvents);
    vCheck("B8c", g_iResetEvents == 1, szDetail3);

    /* after a release the counter starts from zero again, so a second hold
       fires again */
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 20);
    vResetRecorder();
    int iSecondResetAt = iFindFirstResetSample();
    char szDetail4[160];
    snprintf(szDetail4, sizeof(szDetail4), "second hold: first reset on sample %d", iSecondResetAt);
    vCheck("B8d", iSecondResetAt == 502, szDetail4);
}

static void vTestB9_NoInterference(void)
{
    printf("B9  the side button never produces a main button action\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_MULTISTATE_INPUT);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* hold the side button long enough for the reset */
    vScanCycles(u32DioWithSidePressed(), 600);

    char szDetail[160];
    snprintf(szDetail, sizeof(szDetail), "resets=%d mainActions=%d", g_iResetEvents, g_u8ActionCount);
    vCheck("B9", g_iResetEvents == 1 && g_u8ActionCount == 0, szDetail);
}

static void vTestB10_ModeReadOnEveryPress(void)
{
    printf("B10 the mode is read from the configuration cluster on every press\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_TOGGLE);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* a press in toggle mode */
    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 50);
    int iToggle = iCountAction(BUTTON_TOGGLE_ACTION);

    /* the mode changes to momentary */
    vSetMode(E_CLD_BUTTON_MODE_MOMENTARY_ON_OFF);
    vResetRecorder();
    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 50);

    char szDetail[200];
    snprintf(szDetail, sizeof(szDetail), "toggle after 1st press=%d, pressed after 2nd=%d released=%d",
             iToggle,
             iCountAction(BUTTON_MOMENTRAY_PRESSED_ACTION),
             iCountAction(BUTTON_MOMENTARY_RELEASED_ACTION));
    vCheck("B10",
           iToggle == 1 &&
           iCountAction(BUTTON_MOMENTRAY_PRESSED_ACTION) == 1 &&
           iCountAction(BUTTON_MOMENTARY_RELEASED_ACTION) == 1,
           szDetail);
}


static void vTestB11_LongPressToggleMode(void)
{
    printf("B11 long press in toggle mode\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_TOGGLE);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* hold for 5 s */
    vScanCycles(u32DioWithMainPressed(), 500);
    int iWhileHeld = g_u8ActionCount;
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 60);

    char szDetail[200];
    snprintf(szDetail, sizeof(szDetail), "whileHeld=%d total=%d toggles=%d longPressed=%d",
             iWhileHeld, g_u8ActionCount,
             iCountAction(BUTTON_TOGGLE_ACTION),
             iCountAction(BUTTON_LONG_PRESSED_ACTION));
    vCheck("B11",
           iCountAction(BUTTON_TOGGLE_ACTION) == 1 &&
           iCountAction(BUTTON_LONG_PRESSED_ACTION) == 0,
           szDetail);
}

static void vTestB12_LongPressMomentaryMode(void)
{
    printf("B12 long press in momentary mode\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_MOMENTARY_ON_OFF);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    vScanCycles(u32DioWithMainPressed(), 500);
    int iWhileHeld = g_u8ActionCount;
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 60);

    char szDetail[220];
    snprintf(szDetail, sizeof(szDetail), "whileHeld=%d pressed=%d released=%d toggles=%d",
             iWhileHeld,
             iCountAction(BUTTON_MOMENTRAY_PRESSED_ACTION),
             iCountAction(BUTTON_MOMENTARY_RELEASED_ACTION),
             iCountAction(BUTTON_TOGGLE_ACTION));
    vCheck("B12",
           iCountAction(BUTTON_MOMENTRAY_PRESSED_ACTION) == 1 &&
           iCountAction(BUTTON_MOMENTARY_RELEASED_ACTION) == 1 &&
           iCountAction(BUTTON_TOGGLE_ACTION) == 0,
           szDetail);
}

static void vTestB13_BothButtonsPressed(void)
{
    printf("B13 both buttons pressed at the same time\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_TOGGLE);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* both buttons down and kept down: the main button must still work and
       the side button must still reach its 5 s threshold */
    g_u32DioState = 0;
    vScanCycles(g_u32DioState, 600);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 20);

    char szDetail[200];
    snprintf(szDetail, sizeof(szDetail), "toggles=%d resets=%d",
             iCountAction(BUTTON_TOGGLE_ACTION), g_iResetEvents);
    vCheck("B13",
           iCountAction(BUTTON_TOGGLE_ACTION) == 1 && g_iResetEvents == 1,
           szDetail);
}

static void vTestB14_ModeChangeDuringHold(void)
{
    printf("B14 the mode is re-read on every scan, also while the button is held\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_TOGGLE);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* press, then change the mode while the button is still down */
    vScanCycles(u32DioWithMainPressed(), 10);
    vSetMode(E_CLD_BUTTON_MODE_MOMENTARY_ON_OFF);
    vScanCycles(u32DioWithMainPressed(), 10);
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 60);

    char szDetail[220];
    snprintf(szDetail, sizeof(szDetail), "toggles=%d momPressed=%d momReleased=%d",
             iCountAction(BUTTON_TOGGLE_ACTION),
             iCountAction(BUTTON_MOMENTRAY_PRESSED_ACTION),
             iCountAction(BUTTON_MOMENTARY_RELEASED_ACTION));
    /* The mode is re-read on every 10 ms scan, so switching the mode while
       the button is down makes the release be handled by the NEW mode. The
       bPressed flag survives the switch, so the momentary handler emits a
       RELEASED event although it never saw the press. This is a real
       property of the shipped code, not a defect of the test. */
    vCheck("B14",
           iCountAction(BUTTON_TOGGLE_ACTION) == 1 &&
           iCountAction(BUTTON_MOMENTRAY_PRESSED_ACTION) == 0 &&
           iCountAction(BUTTON_MOMENTARY_RELEASED_ACTION) == 1,
           szDetail);
}

static void vTestB15_ClickRateLimit(void)
{
    printf("B15 five fast clicks in multistate mode\n");
    vResetRecorder();
    vSetMode(E_CLD_BUTTON_MODE_MULTISTATE_INPUT);
    g_u32DioState = BTN_MASK | BTN_RESET_MASK;
    vScanCycles(g_u32DioState, 5);
    vResetRecorder();

    /* five clicks, 100 ms each, 100 ms apart: the state machine only knows
       up to a triple click */
    int i;
    for (i = 0; i < 5; i++)
    {
        vScanCycles(u32DioWithMainPressed(), 10);
        vScanCycles(BTN_MASK | BTN_RESET_MASK, 10);
    }
    vScanCycles(BTN_MASK | BTN_RESET_MASK, 60);

    char szDetail[220];
    snprintf(szDetail, sizeof(szDetail), "total=%d single=%d double=%d triple=%d long=%d",
             g_u8ActionCount,
             iCountAction(BUTTON_SINGLE_CLICK_ACTION),
             iCountAction(BUTTON_DOUBLE_CLICK_ACTION),
             iCountAction(BUTTON_TRIPLE_CLICK_ACTION),
             iCountAction(BUTTON_LONG_PRESSED_ACTION));
    vCheck("B15",
           iCountAction(BUTTON_TRIPLE_CLICK_ACTION) == 1 &&
           iCountAction(BUTTON_SINGLE_CLICK_ACTION) == 0 &&
           iCountAction(BUTTON_DOUBLE_CLICK_ACTION) == 0,
           szDetail);
}

/* ------------------------------------------------------------------ main */

int main(void)
{
    printf("=== button scanner test (real app_buttons.c) ===\n\n");
    APP_vConfigureButtons();

    vTestB1_ShortPressToggleMode();
    vTestB2_MomentaryMode();
    vTestB3_SingleClickMultistate();
    vTestB4_DoubleClick();
    vTestB5_TripleClick();
    vTestB6_LongPress();
    vTestB7_SideButtonShortHold();
    vTestB8_SideButtonHeldAtPowerOn();
    vTestB9_NoInterference();
    vTestB10_ModeReadOnEveryPress();
    vTestB11_LongPressToggleMode();
    vTestB12_LongPressMomentaryMode();
    vTestB13_BothButtonsPressed();
    vTestB14_ModeChangeDuringHold();
    vTestB15_ClickRateLimit();

    printf("\n%d failure(s)\n", iFailures);
    return iFailures ? 1 : 0;
}
