#pragma once

// =============================================================================
//  web_ui.h — HTTP management interface
//
//  Served at the device IP in station mode and at 192.168.4.1 in AP mode:
//
//      /                vault: unlock form, or the entry list
//      /unlock (POST)   master password -> session cookie
//      /create (POST)   create a new vault (password + confirmation)
//      /new             new entry form
//      /edit?id=N       edit entry N
//      /save (POST)     create or update an entry
//      /delete (POST)   remove an entry
//      /lock            lock the vault and drop the session
//      /wifi            network setup (scan, join, AP name/password, forget)
//
//  The vault itself stays closed until the master password is given here, even
//  if it is unlocked on the touchscreen: a browser session is required.
// =============================================================================

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void web_ui_begin(void);
void web_ui_loop(void);

#ifdef __cplusplus
}
#endif
