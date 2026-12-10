#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_SSID_LEN     33
#define NET_PASS_LEN     65
#define NET_SERVER_LEN   160
#define NET_USER_LEN     33

typedef struct {
    char     ssid[NET_SSID_LEN];
    char     pass[NET_PASS_LEN];
    char     server[NET_SERVER_LEN];   // e.g. http://192.168.1.20:8000/media/
    char     http_user[NET_USER_LEN];  // .htpasswd user ("" = no auth)
    char     http_pass[NET_PASS_LEN];  // .htpasswd password
    uint16_t slide_sec;
    uint8_t  volume;
} net_config_t;

void net_config_load(net_config_t* cfg);
bool net_config_save(const net_config_t* cfg);
void net_config_defaults(net_config_t* cfg);

// Blocking connect. Always tears down any previous attempt first.
bool net_connect(const net_config_t* cfg, uint32_t timeout_ms);

bool net_is_connected(void);

// mDNS so a server can be addressed as http://myhost.local:8000/ and survive a
// change of LAN (its numeric IP will not)
bool net_mdns_start(const char* hostname);

// Quick reachability check of a URL (used to warn when Server points at a stale IP)
bool net_probe_url(const char* url, const char* user, const char* pass,
                   uint32_t timeout_ms);

// Full network report: local addressing, subnet comparison against the server, DNS
// resolution and a raw TCP connect. Prints everything to the serial console.
void net_diag_report(const char* url);
const char* net_ip_string(void);

// WiFi.status() in words, for the UI
const char* net_status_text(void);

// Blocking scan; fills up to max SSIDs (strongest first). Returns count.
int net_scan(char out[][NET_SSID_LEN], int max);

#ifdef __cplusplus
}
#endif
