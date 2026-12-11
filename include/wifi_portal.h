#pragma once

// =============================================================================
//  wifi_portal.h — persistent WiFi config with an access-point fallback
//
//  Behaviour:
//    * credentials live in NVS; if none are stored the device starts an AP
//    * in AP mode it serves a small setup page on http://192.168.4.1/ where a
//      network can be picked from a scan and the password entered
//    * in STA mode it joins the stored network (three attempts, full radio
//      reset between them) and reports IP / RSSI / channel / gateway
//    * the AP SSID and password are shown on screen so the user can connect
//
//  The AP password is generated once (random 8 chars) and kept in NVS, so the
//  screen can show a stable credential instead of a new one on every boot.
// =============================================================================

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SSID_LEN   33
#define WIFI_PASS_LEN   65

typedef enum {
    WIFI_STATE_AP = 0,      // no config (or setup mode): serving the portal
    WIFI_STATE_CONNECTING,
    WIFI_STATE_STA,         // joined a network
    WIFI_STATE_FAILED
} wifi_state_t;

// Load config and either join a network or raise the setup AP
void wifi_begin(void);

// Serve portal requests; call from loop()
void wifi_loop(void);

bool          wifi_is_configured(void);
wifi_state_t  wifi_state(void);

const char*   wifi_ap_ssid(void);
const char*   wifi_ap_pass(void);
const char*   wifi_ap_url(void);       // e.g. http://192.168.4.1/

const char*   wifi_ssid(void);         // configured network
const char*   wifi_ip(void);
const char*   wifi_gateway(void);
int           wifi_rssi(void);
int           wifi_channel(void);
const char*   wifi_state_text(void);   // one line, for the display

// Drop the stored credentials and raise the setup AP again
bool wifi_forget(void);

// Retry the STA connection (used by the UI)
bool wifi_reconnect(void);

// Enter setup AP without discarding the stored config (to change networks)
bool wifi_start_setup(void);

// ---------------------------------------------------------------------------
//  On-device setup
// ---------------------------------------------------------------------------

// Scan for networks (blocking, ~2-3 s). SSIDs are de-duplicated. Returns count.
int wifi_scan(char out[][WIFI_SSID_LEN], int max);

// Save credentials and join that network. Clears "AP only" mode. Blocking
// (up to ~24 s) - call it from a worker task, not the LVGL task.
bool wifi_join(const char* ssid, const char* pass);

// Stay an access point even when credentials are stored (and on later boots).
// False puts the device back into station mode with the stored network.
bool wifi_set_ap_only(bool ap_only);
bool wifi_is_ap_only(void);

// Rename / re-key the setup access point (password must be 8..63 chars).
bool wifi_set_ap_credentials(const char* ssid, const char* pass);

// True while the setup access point is up
bool wifi_ap_running(void);

#ifdef __cplusplus
}
#endif
