#include "net_config.h"
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <string.h>

static const char* NVS_NS = "cydmedia";
static bool s_connected = false;
static char s_ip[20] = "0.0.0.0";
static char s_status[40] = "offline";

void net_config_defaults(net_config_t* cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->ssid[0] = '\0';
    cfg->pass[0] = '\0';
    // python3 -m http.server 8000 --directory ~/media
    strncpy(cfg->server, "http://192.168.1.100:8000/", NET_SERVER_LEN - 1);
    cfg->http_user[0] = '\0';   // empty = no HTTP auth
    cfg->http_pass[0] = '\0';
    cfg->slide_sec = 8;
    cfg->volume    = 60;
}

void net_config_load(net_config_t* cfg) {
    if (!cfg) return;
    net_config_defaults(cfg);

    Preferences prefs;
    if (!prefs.begin(NVS_NS, true)) {
        Serial.println("[CFG] NVS unavailable, defaults only");
        return;
    }

    String ssid = prefs.getString("ssid", "");
    String pass = prefs.getString("pass", "");
    String srv  = prefs.getString("server", "");
    String usr  = prefs.getString("httpuser", "");
    String hpass= prefs.getString("httppass", "");
    uint16_t slide = prefs.getUShort("slide", cfg->slide_sec);
    uint8_t  vol   = prefs.getUChar("vol", cfg->volume);
    prefs.end();

    if (ssid.length())  { strncpy(cfg->ssid, ssid.c_str(), NET_SSID_LEN - 1);   cfg->ssid[NET_SSID_LEN - 1] = '\0'; }
    strncpy(cfg->pass, pass.c_str(), NET_PASS_LEN - 1);
    cfg->pass[NET_PASS_LEN - 1] = '\0';
    if (srv.length())   { strncpy(cfg->server, srv.c_str(), NET_SERVER_LEN - 1); cfg->server[NET_SERVER_LEN - 1] = '\0'; }
    strncpy(cfg->http_user, usr.c_str(), NET_USER_LEN - 1);
    cfg->http_user[NET_USER_LEN - 1] = '\0';
    strncpy(cfg->http_pass, hpass.c_str(), NET_PASS_LEN - 1);
    cfg->http_pass[NET_PASS_LEN - 1] = '\0';

    if (slide >= 3 && slide <= 120) cfg->slide_sec = slide;
    if (vol <= 100) cfg->volume = vol;

    Serial.printf("[CFG] ssid='%s' server='%s' http_user='%s' slide=%us vol=%u\n",
                  cfg->ssid, cfg->server, cfg->http_user,
                  (unsigned)cfg->slide_sec, (unsigned)cfg->volume);
}

bool net_config_save(const net_config_t* cfg) {
    if (!cfg) return false;

    Preferences prefs;
    if (!prefs.begin(NVS_NS, false)) {
        Serial.println("[CFG] NVS open for write failed");
        return false;
    }
    prefs.putString("ssid", cfg->ssid);
    prefs.putString("pass", cfg->pass);
    prefs.putString("server", cfg->server);
    prefs.putString("httpuser", cfg->http_user);
    prefs.putString("httppass", cfg->http_pass);
    prefs.putUShort("slide", cfg->slide_sec);
    prefs.putUChar("vol", cfg->volume);
    prefs.end();

    Serial.printf("[CFG] saved (ssid='%s')\n", cfg->ssid);
    return true;
}

// -----------------------------------------------------------------------------
// WiFi
// -----------------------------------------------------------------------------
bool net_connect(const net_config_t* cfg, uint32_t timeout_ms) {
    if (!cfg || cfg->ssid[0] == '\0') {
        strncpy(s_status, "no SSID set", sizeof(s_status) - 1);
        s_connected = false;
        Serial.println("[NET] no SSID configured");
        return false;
    }

    Serial.printf("[NET] connecting to '%s' (pass %s)\n",
                  cfg->ssid, cfg->pass[0] ? "set" : "empty");

    // Always start from a clean radio state: a previous failed attempt or a
    // half-open connection is the usual reason a second begin() never connects.
    WiFi.persistent(false);
    WiFi.disconnect(true, true);
    delay(120);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(false);

    WiFi.begin(cfg->ssid, cfg->pass);
    strncpy(s_status, "connecting...", sizeof(s_status) - 1);

    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED) {
        if (millis() - start > timeout_ms) {
            wl_status_t st = WiFi.status();
            snprintf(s_status, sizeof(s_status), "failed (%d)", (int)st);
            Serial.printf("[NET] timeout, WiFi.status()=%d\n", (int)st);
            if (st == WL_NO_SSID_AVAIL)      Serial.println("[NET]   -> SSID not found (check name/case)");
            else if (st == WL_CONNECT_FAILED) Serial.println("[NET]   -> wrong password");
            else if (st == WL_CONNECTED)      Serial.println("[NET]   -> connected");
            s_connected = false;
            return false;
        }
        delay(150);
    }

    strncpy(s_ip, WiFi.localIP().toString().c_str(), sizeof(s_ip) - 1);
    s_ip[sizeof(s_ip) - 1] = '\0';
    snprintf(s_status, sizeof(s_status), "%s", s_ip);

    s_connected = true;
    Serial.printf("[NET] connected, IP %s  RSSI %d dBm  ch %d\n",
                  s_ip, WiFi.RSSI(), WiFi.channel());
    return true;
}

bool net_is_connected(void) {
    return s_connected && WiFi.status() == WL_CONNECTED;
}

const char* net_ip_string(void) {
    return s_ip;
}

const char* net_status_text(void) {
    return s_status;
}

int net_scan(char out[][NET_SSID_LEN], int max) {
    if (max <= 0) return 0;

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(true, true);
    delay(100);

    Serial.println("[NET] scanning...");
    int found = WiFi.scanNetworks(false, false);   // blocking, no hidden
    if (found <= 0) {
        Serial.println("[NET] scan found nothing");
        WiFi.scanDelete();
        return 0;
    }

    int n = 0;
    for (int i = 0; i < found && n < max; i++) {
        String s = WiFi.SSID(i);
        if (s.length() == 0) continue;
        strncpy(out[n], s.c_str(), NET_SSID_LEN - 1);
        out[n][NET_SSID_LEN - 1] = '\0';
        Serial.printf("[NET]   %2d: %-24s %d dBm\n", n + 1, out[n], WiFi.RSSI(i));
        n++;
    }
    WiFi.scanDelete();
    return n;
}
