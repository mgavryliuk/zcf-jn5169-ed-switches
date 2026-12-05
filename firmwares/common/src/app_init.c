#include <jendefs.h>

#include "bdb_api.h"
#include "dbg.h"
#include "pwrm.h"
#include "zps_apl_af.h"
#include "PDM.h"
#include "ZQueue.h"
#include "ZTimer.h"

#include "pdum_gen.h"

#include "app_init.h"
#include "app_led.h"
#include "app_node.h"
#include "app_battery.h"
#include "app_buttons.h"

// TRUE when the records in the EEPROM were not written by this firmware.
PRIVATE bool_t bPdmFormatMismatch = FALSE;

PUBLIC bool_t APP_bPdmFormatMismatch(void)
{
    return bPdmFormatMismatch;
}

PRIVATE void vCheckPdmFormat(void)
{
    // Records left in EEPROM by another firmware (e.g. stock Xiaomi) survive
    // flashing and break the network steering, so they have to be dropped.
    //
    // The records are NOT wiped here: the wipe would also destroy the
    // settings of this device (the button mode and the reset protection),
    // and it would happen on every power cycle for as long as the marker
    // cannot be written back. Instead the marker is written and the NETWORK
    // records are reset after the stack is up - see APP_vInitialise().
    uint32 u32Format = 0;
    uint16 u16BytesRead = 0;
    PDM_teStatus eStatus = PDM_eReadDataFromRecord(PDM_ID_APP_FORMAT, &u32Format, sizeof(u32Format), &u16BytesRead);
    if ((eStatus == PDM_E_STATUS_OK) && (u16BytesRead == sizeof(u32Format)) && (u32Format == PDM_APP_FORMAT_VERSION))
    {
        return;
    }

    DBG_vPrintf(TRACE_INIT, "APP INIT: PDM format mismatch (status %d, value %08x). The network records will be reset, the settings are kept\n", eStatus, u32Format);
    bPdmFormatMismatch = TRUE;

    u32Format = PDM_APP_FORMAT_VERSION;
    eStatus = PDM_eSaveRecordData(PDM_ID_APP_FORMAT, &u32Format, sizeof(u32Format));
    if (eStatus != PDM_E_STATUS_OK)
    {
        DBG_vPrintf(TRACE_INIT, "APP INIT: PDM format marker not saved (status %d)\n", eStatus);
    }
}

PUBLIC void APP_vInitialise(tpfExtendedStatusCallBack pfExtendedStatusCallBack)
{
    DBG_vPrintf(TRACE_INIT, "APP INIT: APP_vInitialise called\n");

    // The battery is measured here, before anything else.
    //
    // This is the quiet window of the cold start: the analogue domain is on
    // (vAPConfigure() has already run in vAppMain()), but the stack has not
    // been initialised yet and the radio has not been touched, so nothing
    // draws current from VDD1 while the ADC reads it.
    //
    // The value is kept, and it is published when the device reports that it
    // is on the network (APP_vOnNetworkUp()), which only happens when the
    // device really is registered in the network. A device that does not
    // join publishes nothing and wastes nothing.
    APP_vCaptureBattery();

    PDM_eInitialise(0);
    vCheckPdmFormat();
    DBG_vPrintf(TRACE_INIT, "APP INIT: Set PWRM_vInit(E_AHI_SLEEP_OSCON_RAMON)\n");
    PWRM_vInit(E_AHI_SLEEP_OSCON_RAMON);
    DBG_vPrintf(TRACE_INIT, "APP INIT: Init PDUM\n");
    PDUM_vInit();
    DBG_vPrintf(TRACE_INIT, "APP INIT: Set extended status callback\n");
    ZPS_vExtendedStatusSetCallback(pfExtendedStatusCallBack);
    DBG_vPrintf(TRACE_INIT, "APP INIT: Calling APP_vInitialiseNode\n");
    APP_vInitialiseNode();

    DBG_vPrintf(TRACE_INIT, "APP INIT: Calling APP_vSetupLeds\n");
    APP_vSetupLeds();
    DBG_vPrintf(TRACE_INIT, "APP INIT: Calling APP_vConfigureButtons\n");
    APP_vConfigureButtons();
}
