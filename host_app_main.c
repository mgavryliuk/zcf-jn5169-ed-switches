/* The host build of the main loop of the firmware.
 *
 * app_main.c is compiled as it is, without a single change: this file only
 * includes it, so that the private functions of the file can be reached.
 * The firmware tries to go to sleep in vAttemptToSleep(), and that is where
 * it asks the power manager to schedule the wake-up timer for the next
 * periodic wake-up. The test has to be able to run that step, otherwise the
 * periodic wake-up cannot be reproduced on the host.
 */
#include "firmwares/common/src/app_main.c"

/* Runs one turn of the sleep attempt of the firmware. */
PUBLIC void Flow_vAttemptToSleep(void)
{
    vAttemptToSleep();
}
