#include "net_config.h"
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <lwip/dns.h>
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
static const char* wl_status_name(wl_status_t st) {
    switch (st) {
        case WL_IDLE_STATUS:     return "idle";
        case WL_NO_SSID_AVAIL:   return "SSID not found";
        case WL_SCAN_COMPLETED:  return "scan done";
        case WL_CONNECTED:       return "connected";
        case WL_CONNECT_FAILED:  return "connect failed (usually wrong password)";
        case WL_CONNECTION_LOST: return "connection lost";
        case WL_DISCONNECTED:    return "disconnected (auth/assoc refused)";
        default:                 return "unknown";
    }
}

// On failure, report what the radio can actually see: wrong password, hidden
// SSID, 5 GHz-only AP and WPA3-only security all fail in different ways.
static void net_diagnose_scan(const char* want_ssid) {
    Serial.println("[NET] scanning to diagnose...");
    int n = WiFi.scanNetworks(false, false);
    if (n <= 0) {
        Serial.printf("[NET]   scan returned %d networks (radio ok?)\n", n);
        WiFi.scanDelete();
        return;
    }

    bool found = false;
    for (int i = 0; i < n; i++) {
        String ssid = WiFi.SSID(i);
        if (ssid != want_ssid) continue;

        found = true;
        int auth = (int)WiFi.encryptionType(i);
        Serial.printf("[NET]   '%s' visible: RSSI %d dBm, ch %d, auth mode %d\n",
                      want_ssid, WiFi.RSSI(i), WiFi.channel(i), auth);
        if (auth == WIFI_AUTH_WPA3_PSK) {
            Serial.println("[NET]   WPA3-only AP: the ESP32 needs WPA2 or WPA2/WPA3 mixed mode");
        } else if (auth == WIFI_AUTH_WPA2_ENTERPRISE || auth == WIFI_AUTH_WPA_ENTERPRISE) {
            Serial.println("[NET]   enterprise (802.1X) AP: not supported by this firmware");
        } else if (auth == WIFI_AUTH_OPEN && want_ssid[0]) {
            Serial.println("[NET]   open network: the password field must be empty");
        }
    }
    if (!found) {
        Serial.printf("[NET]   '%s' NOT among %d visible networks%s\n",
                      want_ssid, n,
                      (WiFi.channel(0) > 14) ? " - 5 GHz only?" : "");
    }
    WiFi.scanDelete();
}

bool net_connect(const net_config_t* cfg, uint32_t timeout_ms) {
    if (!cfg || cfg->ssid[0] == '\0') {
        strncpy(s_status, "no SSID set", sizeof(s_status) - 1);
        s_connected = false;
        Serial.println("[NET] no SSID configured");
        return false;
    }

    Serial.printf("[NET] target '%s', password %u chars\n",
                  cfg->ssid, (unsigned)strlen(cfg->pass));

    WiFi.persistent(false);

    const int attempts = 3;
    uint32_t per_attempt = timeout_ms / attempts;

    for (int attempt = 1; attempt <= attempts; attempt++) {
        // A hard radio reset before each attempt: re-calling begin() on a driver
        // that is half-associated is the classic reason it never connects.
        WiFi.mode(WIFI_OFF);
        delay(250);
        WiFi.mode(WIFI_STA);
        delay(150);
        WiFi.setSleep(false);
        WiFi.setAutoReconnect(false);

        Serial.printf("[NET] attempt %d/%d\n", attempt, attempts);
        WiFi.begin(cfg->ssid, cfg->pass);

        uint32_t start = millis();
        while (millis() - start < per_attempt) {
            if (WiFi.status() == WL_CONNECTED) break;
            delay(150);
        }

        if (WiFi.status() == WL_CONNECTED) {
            strncpy(s_ip, WiFi.localIP().toString().c_str(), sizeof(s_ip) - 1);
            s_ip[sizeof(s_ip) - 1] = '\0';
            snprintf(s_status, sizeof(s_status), "%s", s_ip);
            s_connected = true;
            Serial.printf("[NET] connected on attempt %d, IP %s, RSSI %d dBm, ch %d\n",
                          attempt, s_ip, WiFi.RSSI(), WiFi.channel());
            return true;
        }

        wl_status_t st = WiFi.status();
        Serial.printf("[NET] attempt %d failed: status %d = %s\n",
                      attempt, (int)st, wl_status_name(st));
        delay(300);
    }

    net_diagnose_scan(cfg->ssid);

    wl_status_t st = WiFi.status();
    if (st == WL_NO_SSID_AVAIL)   snprintf(s_status, sizeof(s_status), "SSID not found");
    else if (st == WL_CONNECT_FAILED) snprintf(s_status, sizeof(s_status), "wrong password?");
    else                          snprintf(s_status, sizeof(s_status), "WiFi failed (%d)", (int)st);

    s_connected = false;
    return false;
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

bool net_mdns_start(const char* hostname) {
    if (!hostname || !hostname[0]) return false;

    static bool started = false;
    if (started) return true;          // avoids 'Service already exists' spam

    if (!MDNS.begin(hostname)) {
        Serial.printf("[MDNS] start failed for '%s'\n", hostname);
        return false;
    }
    MDNS.addService("http", "tcp", 80);
    started = true;
    Serial.printf("[MDNS] %s.local  (server URLs may use .local names)\n", hostname);
    return true;
}

bool net_probe_url(const char* url, const char* user, const char* pass,
                   uint32_t timeout_ms) {
    if (!url || !url[0]) return false;

    // static: HTTPClient + client are large, and this runs from setup()'s frame
    static HTTPClient http;
    static WiFiClient client;

    http.setConnectTimeout(timeout_ms);
    http.setTimeout(timeout_ms);
    http.setReuse(false);

    if (!http.begin(client, url)) {
        Serial.printf("[SRV] cannot parse URL '%s'\n", url);
        return false;
    }

    // .htpasswd: without this the probe always reports 401 even when the app's
    // credentials are fine
    if (user && user[0]) http.setAuthorization(user, pass ? pass : "");

    int code = http.GET();       // 4xx/5xx still proves the host answered
    http.end();

    if (code > 0) {
        Serial.printf("[SRV] %s answered: HTTP %d%s\n", url, code,
                      (code == 401) ? "  (.htpasswd credentials rejected)" : "");
        return true;
    }

    Serial.printf("[SRV] %s unreachable (%d)\n", url, code);
    Serial.printf("[SRV] this device is %s - if the server IP changed with the network,\n",
                  s_ip);
    Serial.println("[SRV] update Settings -> Server, or use http://<host>.local:8000/");
    return false;
}

// host[:port] out of an http:// URL
static bool parse_host_port(const char* url, char* host, size_t host_len, uint16_t* port) {
    if (!url) return false;

    const char* p = url;
    if (strncmp(p, "http://", 7) == 0) p += 7;
    else if (strncmp(p, "https://", 8) == 0) p += 8;

    size_t n = 0;
    *port = 80;
    while (*p && *p != '/' && *p != ':' && n + 1 < host_len) host[n++] = *p++;
    host[n] = '\0';

    if (*p == ':') {
        p++;
        int v = 0;
        while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
        if (v > 0) *port = (uint16_t)v;
    }
    return n > 0;
}

void net_diag_report(const char* url) {
    Serial.println("[DIAG] ---------------- network report ----------------");

    if (!net_is_connected()) {
        Serial.printf("[DIAG] not connected: %s\n", s_status);
        return;
    }

    IPAddress ip   = WiFi.localIP();
    IPAddress mask = WiFi.subnetMask();
    IPAddress gw   = WiFi.gatewayIP();
    IPAddress dns  = WiFi.dnsIP();

    Serial.printf("[DIAG] ssid   %s  ch %d  RSSI %d dBm\n",
                  WiFi.SSID().c_str(), WiFi.channel(), WiFi.RSSI());
    Serial.printf("[DIAG] ip     %s\n", ip.toString().c_str());
    Serial.printf("[DIAG] mask   %s\n", mask.toString().c_str());
    Serial.printf("[DIAG] gw     %s\n", gw.toString().c_str());
    Serial.printf("[DIAG] dns    %s\n", dns.toString().c_str());

    char host[64];
    uint16_t port = 80;
    if (!parse_host_port(url, host, sizeof(host), &port)) {
        Serial.printf("[DIAG] bad URL: %s\n", url ? url : "(null)");
        return;
    }
    Serial.printf("[DIAG] server %s:%u\n", host, port);

    IPAddress sip;
    if (sip.fromString(host)) {
        Serial.printf("[DIAG] server is a literal IP (%s), no DNS needed\n", host);
    } else {
        Serial.printf("[DIAG] resolving %s ...\n", host);
        if (WiFi.hostByName(host, sip) != 1) {
            Serial.printf("[DIAG] DNS FAILED for %s (mDNS only works for .local names)\n", host);
            return;
        }
        Serial.printf("[DIAG] resolved to %s\n", sip.toString().c_str());
    }

    bool same = true;
    for (int i = 0; i < 4; i++) {
        if ((ip[i] & mask[i]) != (sip[i] & mask[i])) same = false;
    }
    Serial.printf("[DIAG] subnet   server is %s this subnet (%s/%s vs %s)\n",
                  same ? "ON" : "NOT ON",
                  ip.toString().c_str(), mask.toString().c_str(), sip.toString().c_str());
    if (!same) {
        Serial.println("[DIAG]   reachable only if a router forwards between the two LANs.");
        Serial.println("[DIAG]   A DHCP reservation only helps on the LAN it belongs to.");
    }

    NetworkClient probe;
    probe.setTimeout(3);
    uint32_t t0 = millis();
    bool open = probe.connect(sip, port, 3000);
    uint32_t ms = millis() - t0;
    Serial.printf("[DIAG] TCP %s:%u -> %s (%lu ms)\n", sip.toString().c_str(), port,
                  open ? "CONNECTED" : "FAILED", (unsigned long)ms);
    if (open) probe.stop();

    if (open) {
        Serial.printf("[DIAG] server answered; if downloads still fail check HTTP auth/404\n");
    } else if (same) {
        Serial.println("[DIAG] same subnet but no TCP: server down, firewall, or wrong port");
    } else {
        Serial.println("[DIAG] different subnet and no TCP: the CYD cannot reach this server");
        Serial.println("[DIAG]   -> join the SSID whose LAN holds 192.168.86.24, or move the server");
    }
    Serial.println("[DIAG] ------------------------------------------------");
}

int net_scan(char out[][NET_SSID_LEN], int max) {
    if (max <= 0) return 0;

    // Scanning does NOT require dropping the association; doing so left the
    // device offline afterwards (every later HTTP request failed with -1).
    bool was_connected = net_is_connected();

    WiFi.persistent(false);
    if (WiFi.getMode() != WIFI_STA) WiFi.mode(WIFI_STA);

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

    if (was_connected && !net_is_connected()) {
        Serial.println("[NET] association dropped during the scan - reconnect in Settings");
        s_connected = false;
        strncpy(s_status, "reconnect needed", sizeof(s_status) - 1);
    }
    return n;
}
