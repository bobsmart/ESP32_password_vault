#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_SSID_LEN     33
#define NET_PASS_LEN     65
#define NET_SERVER_LEN   160

typedef struct {
    char     ssid[NET_SSID_LEN];
    char     pass[NET_PASS_LEN];
    char     server[NET_SERVER_LEN];   // e.g. http://192.168.1.20:8000/media/
    uint16_t slide_sec;                // slideshow dwell time
    uint8_t  volume;                   // 0..100
} net_config_t;

// Load from NVS (defaults filled in when empty)
void net_config_load(net_config_t* cfg);

// Persist to NVS
bool net_config_save(const net_config_t* cfg);

// Reset to compile-time defaults
void net_config_defaults(net_config_t* cfg);

// Blocking WiFi connect (returns true when an IP was obtained)
bool net_connect(const net_config_t* cfg, uint32_t timeout_ms);

bool net_is_connected(void);
const char* net_ip_string(void);

#ifdef __cplusplus
}
#endif
