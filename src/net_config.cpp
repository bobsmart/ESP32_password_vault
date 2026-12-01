#include "net_config.h"
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <string.h>

static const char* NVS_NS = "cydmedia";
static bool s_connected = false;
static char s_ip[20] = "0.0.0.0";

void net_config_defaults(net_config_t* cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    // Leave WiFi blank so the Settings screen asks for it on first boot
    cfg->ssid[0]   = '\0';
    cfg->pass[0]   = '\0';
    // Python one-liner on the PC:
    //   python3 -m http.server 8000 --directory ~/media
    strncpy(cfg->server, "http://192.168.1.100:8000/", NET_SERVER_LEN - 1);
    cfg->slide_sec = 8;
    cfg->volume    = 60;
}

void net_config_load(net_config_t* cfg) {
    if (!cfg) return;
    net_config_defaults(cfg);

    Preferences prefs;
    if (!prefs.begin(NVS_NS, true)) {
        Serial.println("[CFG] NVS unavailable, using defaults");
        return;
    }

    String ssid = prefs.getString("ssid", "");
    String pass = prefs.getString("pass", "");
    String srv  = prefs.getString("server", "");
    uint16_t slide = prefs.getUShort("slide", cfg->slide_sec);
    uint8_t  vol   = prefs.getUChar("vol", cfg->volume);
    prefs.end();

    if (ssid.length()) {
        strncpy(cfg->ssid, ssid.c_str(), NET_SSID_LEN - 1);
        cfg->ssid[NET_SSID_LEN - 1] = '\0';
    }
    strncpy(cfg->pass, pass.c_str(), NET_PASS_LEN - 1);
    cfg->pass[NET_PASS_LEN - 1] = '\0';

    if (srv.length()) {
        strncpy(cfg->server, srv.c_str(), NET_SERVER_LEN - 1);
        cfg->server[NET_SERVER_LEN - 1] = '\0';
    }
    if (slide >= 3 && slide <= 120) cfg->slide_sec = slide;
    if (vol <= 100) cfg->volume = vol;

    Serial.printf("[CFG] ssid='%s' server='%s' slide=%us vol=%u\n",
                  cfg->ssid, cfg->server,
                  (unsigned)cfg->slide_sec, (unsigned)cfg->volume);
}

bool net_config_save(const net_config_t* cfg) {
    if (!cfg) return false;

    Preferences prefs;
    if (!prefs.begin(NVS_NS, false)) return false;

    prefs.putString("ssid", cfg->ssid);
    prefs.putString("pass", cfg->pass);
    prefs.putString("server", cfg->server);
    prefs.putUShort("slide", cfg->slide_sec);
    prefs.putUChar("vol", cfg->volume);
    prefs.end();

    Serial.println("[CFG] saved to NVS");
    return true;
}

bool net_connect(const net_config_t* cfg, uint32_t timeout_ms) {
    if (!cfg || cfg->ssid[0] == '\0') {
        Serial.println("[NET] no SSID configured");
        s_connected = false;
        return false;
    }

    Serial.printf("[NET] connecting to '%s' ...\n", cfg->ssid);

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);          // streaming audio + display: keep latency low
    WiFi.begin(cfg->ssid, cfg->pass);

    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED) {
        if (millis() - start > timeout_ms) {
            Serial.println("[NET] connect timeout");
            s_connected = false;
            return false;
        }
        delay(200);
    }

    strncpy(s_ip, WiFi.localIP().toString().c_str(), sizeof(s_ip) - 1);
    s_ip[sizeof(s_ip) - 1] = '\0';

    s_connected = true;
    Serial.printf("[NET] connected, IP %s  RSSI %d dBm\n", s_ip, WiFi.RSSI());
    return true;
}

bool net_is_connected(void) {
    return s_connected && WiFi.status() == WL_CONNECTED;
}

const char* net_ip_string(void) {
    return s_ip;
}
