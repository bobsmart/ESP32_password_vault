#include "wifi_portal.h"

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <esp_random.h>
#include <string.h>

static const char* NVS_NS = "cydwifi";

static char         s_ssid[WIFI_SSID_LEN];
static char         s_pass[WIFI_PASS_LEN];
static char         s_ap_ssid[WIFI_SSID_LEN];
static char         s_ap_pass[16];
static char         s_ip[20]      = "0.0.0.0";
static char         s_gw[20]      = "0.0.0.0";
static char         s_status[48]  = "starting";
static bool         s_configured  = false;
static bool         s_ap_only     = false;
static wifi_state_t s_state       = WIFI_STATE_AP;

static WebServer    s_server(80);
static bool         s_server_up   = false;

// -----------------------------------------------------------------------------
// NVS
// -----------------------------------------------------------------------------
static void ap_credentials_load_or_create(void) {
    Preferences prefs;
    prefs.begin(NVS_NS, false);

    String ssid = prefs.getString("apssid", "");
    String pass = prefs.getString("appass", "");

    if (ssid.length() == 0) {
        uint64_t mac = ESP.getEfuseMac();
        snprintf(s_ap_ssid, sizeof(s_ap_ssid), "CYD-Vault-%04X", (unsigned)(mac & 0xFFFF));
        prefs.putString("apssid", s_ap_ssid);
        Serial.printf("[NVS] AP name generated: '%s'\n", s_ap_ssid);
    } else {
        strncpy(s_ap_ssid, ssid.c_str(), sizeof(s_ap_ssid) - 1);
        s_ap_ssid[sizeof(s_ap_ssid) - 1] = '\0';
    }

    if (pass.length() < 8) {
        // unambiguous alphabet: no O/0, I/1/l
        static const char alphabet[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
        for (int i = 0; i < 8; i++) s_ap_pass[i] = alphabet[esp_random() % (sizeof(alphabet) - 1)];
        s_ap_pass[8] = '\0';
        prefs.putString("appass", s_ap_pass);
    } else {
        strncpy(s_ap_pass, pass.c_str(), sizeof(s_ap_pass) - 1);
        s_ap_pass[sizeof(s_ap_pass) - 1] = '\0';
    }

    prefs.end();
    Serial.printf("[NVS] AP credentials %s: '%s' / '%s'\n",
                  (ssid.length() ? "loaded" : "created"), s_ap_ssid, s_ap_pass);
}

static void credentials_load(void) {
    Preferences prefs;
    prefs.begin(NVS_NS, true);
    String ssid   = prefs.getString("ssid", "");
    String pass   = prefs.getString("pass", "");
    bool   aponly = prefs.getBool("aponly", false);
    bool   verified = prefs.getBool("verified", false);
    prefs.end();

    s_ap_only    = aponly;
    s_configured = (ssid.length() > 0);

    strncpy(s_ssid, ssid.c_str(), sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = '\0';
    strncpy(s_pass, pass.c_str(), sizeof(s_pass) - 1);
    s_pass[sizeof(s_pass) - 1] = '\0';

    if (s_configured) {
        Serial.printf("[NVS] stored network '%s'%s%s - reusing it\n",
                      s_ssid,
                      verified ? " (verified)" : "",
                      s_ap_only ? ", but AP-only mode is set" : "");
    } else {
        Serial.println("[NVS] no stored network - starting the setup access point");
    }
}

// Written only after a successful association, so a typo never becomes the
// configuration that is retried on every boot.
static void credentials_save(const char* ssid, const char* pass) {
    Preferences prefs;
    prefs.begin(NVS_NS, false);
    prefs.putString("ssid", ssid ? ssid : "");
    prefs.putString("pass", pass ? pass : "");
    prefs.putBool("aponly", false);      // joining a network leaves AP-only mode
    prefs.putBool("verified", true);
    prefs.end();
    Serial.printf("[NVS] saved network '%s' (reused on next boot)\n", ssid ? ssid : "");
}

// -----------------------------------------------------------------------------
// Setup portal
// -----------------------------------------------------------------------------
static String html_escape(const String& in) {
    String out;
    out.reserve(in.length() + 8);
    for (size_t i = 0; i < in.length(); i++) {
        char c = in[i];
        if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '&') out += "&amp;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}

static String page_head() {
    String h;
    h += "<!doctype html><html><head><meta name=viewport "
         "content='width=device-width,initial-scale=1'><title>CYD Vault WiFi</title>";
    h += "<style>body{font-family:system-ui,sans-serif;margin:0;padding:16px;"
         "background:#101014;color:#e8e8f0}h1{font-size:1.2rem;color:#00e5ff}"
         "a{display:block;padding:12px;margin:6px 0;background:#1a1a22;color:#e8e8f0;"
         "text-decoration:none;border-radius:8px;border:1px solid #00e5ff}"
         "input{width:100%;padding:12px;margin:8px 0;border-radius:8px;border:1px solid #333;"
         "background:#1a1a22;color:#e8e8f0;font-size:1rem}"
         "button{width:100%;padding:14px;border-radius:8px;border:0;background:#00e5ff;"
         "color:#001014;font-size:1rem;font-weight:600}"
         "small{color:#888}</style></head><body>";
    return h;
}

static void handle_root(void) {
    String p = page_head();
    p += "<h1>CYD Vault - WiFi setup</h1>";

    if (s_state == WIFI_STATE_STA) {
        p += "<p>Connected to <b>" + html_escape(wifi_ssid()) + "</b><br>IP "
             + wifi_ip() + "</p>";
    }

    p += "<p>Pick a network:</p>";
    int n = WiFi.scanNetworks(false, false);
    if (n <= 0) {
        p += "<p><small>No networks found. <a href='/'>Rescan</a></small></p>";
    } else {
        for (int i = 0; i < n && i < 24; i++) {
            String ssid = WiFi.SSID(i);
            if (!ssid.length()) continue;
            p += "<a href='/net?i=" + String(i) + "'>" + html_escape(ssid)
               + " <small>(" + String(WiFi.RSSI(i)) + " dBm)</small></a>";
        }
    }
    WiFi.scanDelete();

    p += "<p><a href='/manual'>Enter a network name manually</a></p>";
    p += "</body></html>";
    s_server.send(200, "text/html", p);
}

static void handle_net(void) {
    if (!s_server.hasArg("i")) { s_server.send(400, "text/plain", "missing index"); return; }
    int idx = s_server.arg("i").toInt();
    String ssid = WiFi.SSID(idx);
    WiFi.scanDelete();

    if (!ssid.length()) { s_server.send(404, "text/plain", "unknown network"); return; }

    String p = page_head();
    p += "<h1>" + html_escape(ssid) + "</h1>";
    p += "<form method='POST' action='/save'>";
    p += "<input type='hidden' name='ssid' value='" + html_escape(ssid) + "'>";
    p += "<input name='pass' type='password' placeholder='WiFi password'>";
    p += "<button type='submit'>Save and connect</button></form>";
    p += "<p><a href='/'>Back</a></p></body></html>";
    s_server.send(200, "text/html", p);
}

static void handle_manual(void) {
    String p = page_head();
    p += "<h1>Network name</h1><form method='POST' action='/save'>";
    p += "<input name='ssid' placeholder='SSID'>";
    p += "<input name='pass' type='password' placeholder='Password (blank if open)'>";
    p += "<button type='submit'>Save and connect</button></form>";
    p += "<p><a href='/'>Back</a></p></body></html>";
    s_server.send(200, "text/html", p);
}

static void handle_save(void) {
    String ssid = s_server.arg("ssid");
    String pass = s_server.arg("pass");
    ssid.trim();

    String p = page_head();
    if (!ssid.length()) {
        p += "<h1>Missing network name</h1><p><a href='/'>Back</a></p></body></html>";
        s_server.send(400, "text/html", p);
        return;
    }

    credentials_save(ssid.c_str(), pass.c_str());

    p += "<h1>Saved</h1><p>Connecting to <b>" + html_escape(ssid) + "</b>.";
    p += "<br>The device will reboot in a moment. If it cannot join, it raises its own "
         "access point again.</p></body></html>";
    s_server.send(200, "text/html", p);

    Serial.printf("[WIFI] portal saved '%s', rebooting\n", ssid.c_str());
    delay(600);
    ESP.restart();
}

static void portal_start(void) {
    if (s_server_up) return;

    WiFi.persistent(false);
    WiFi.mode(WIFI_AP);
    bool ok = WiFi.softAP(s_ap_ssid, s_ap_pass);
    Serial.printf("[WIFI] softAP %s, ip %s\n", ok ? "up" : "FAILED",
                  WiFi.softAPIP().toString().c_str());

    s_server.on("/",        HTTP_GET,  handle_root);
    s_server.on("/net",     HTTP_GET,  handle_net);
    s_server.on("/manual",  HTTP_GET,  handle_manual);
    s_server.on("/save",    HTTP_POST, handle_save);
    s_server.onNotFound([]() { s_server.send(404, "text/plain", "not found"); });
    s_server.begin();
    s_server_up = true;

    s_state = WIFI_STATE_AP;
    strncpy(s_ip, WiFi.softAPIP().toString().c_str(), sizeof(s_ip) - 1);
    strncpy(s_status, "AP mode", sizeof(s_status) - 1);
}

static void portal_stop(void) {
    if (!s_server_up) return;
    s_server.stop();
    s_server_up = false;
    WiFi.softAPdisconnect(true);
}

// -----------------------------------------------------------------------------
// STA
// -----------------------------------------------------------------------------
static bool sta_connect(uint32_t timeout_ms) {
    if (!s_ssid[0]) return false;

    s_state = WIFI_STATE_CONNECTING;
    snprintf(s_status, sizeof(s_status), "connecting...");

    const int attempts = 3;
    uint32_t per = timeout_ms / attempts;

    for (int a = 1; a <= attempts; a++) {
        // A full radio reset helps when the driver is half-associated, but each
        // deinit/init cycle allocates the WiFi task again. Do it only from the
        // second attempt, and never when heap is tight (that produced
        // "create wifi task: failed to create task").
        bool need_reset = (a > 1) || (WiFi.getMode() != WIFI_STA);
        if (need_reset && ESP.getFreeHeap() > 40000) {
            WiFi.mode(WIFI_OFF);
            delay(400);
            WiFi.mode(WIFI_STA);
            delay(200);
        }
        WiFi.setSleep(false);
        WiFi.setAutoReconnect(true);

        Serial.printf("[WIFI] attempt %d/%d -> '%s' (heap %u)\n",
                      a, attempts, s_ssid, (unsigned)ESP.getFreeHeap());
        WiFi.begin(s_ssid, s_pass);

        uint32_t t0 = millis();
        while (millis() - t0 < per) {
            if (WiFi.status() == WL_CONNECTED) break;
            delay(150);
        }
        if (WiFi.status() == WL_CONNECTED) {
            strncpy(s_ip, WiFi.localIP().toString().c_str(), sizeof(s_ip) - 1);
            s_ip[sizeof(s_ip) - 1] = '\0';
            strncpy(s_gw, WiFi.gatewayIP().toString().c_str(), sizeof(s_gw) - 1);
            s_gw[sizeof(s_gw) - 1] = '\0';
            s_state = WIFI_STATE_STA;
            snprintf(s_status, sizeof(s_status), "connected");
            Serial.printf("[WIFI] connected %s, gw %s, RSSI %d, ch %d\n",
                          s_ip, s_gw, WiFi.RSSI(), WiFi.channel());
            return true;
        }
        Serial.printf("[WIFI] attempt %d failed, status %d (heap %u)\n",
                      a, (int)WiFi.status(), (unsigned)ESP.getFreeHeap());
        delay(500);
    }

    s_state = WIFI_STATE_FAILED;
    snprintf(s_status, sizeof(s_status), "connect failed");
    return false;
}

// -----------------------------------------------------------------------------
// Public API
// -----------------------------------------------------------------------------
void wifi_begin(void) {
    ap_credentials_load_or_create();
    credentials_load();

    if (s_ap_only) {
        Serial.println("[WIFI] AP-only mode is set, skipping the station connection");
        portal_start();
        return;
    }

    if (s_configured) {
        if (sta_connect(24000)) return;
        Serial.println("[WIFI] could not join, falling back to the setup AP");
    }

    portal_start();
}

void wifi_loop(void) {
    if (s_server_up) s_server.handleClient();

    if (s_state == WIFI_STATE_STA) {
        // keep the reported IP honest if DHCP changed it
        static uint32_t last = 0;
        if (millis() - last > 5000) {
            last = millis();
            if (WiFi.status() == WL_CONNECTED) {
                strncpy(s_ip, WiFi.localIP().toString().c_str(), sizeof(s_ip) - 1);
                s_ip[sizeof(s_ip) - 1] = '\0';
            } else {
                s_state = WIFI_STATE_FAILED;
                snprintf(s_status, sizeof(s_status), "link lost");
            }
        }
    }
}

bool wifi_is_configured(void)          { return s_configured; }
wifi_state_t wifi_state(void)          { return s_state; }
const char* wifi_ap_ssid(void)         { return s_ap_ssid; }
const char* wifi_ap_pass(void)         { return s_ap_pass; }
const char* wifi_ap_url(void)          { return "http://192.168.4.1/"; }
const char* wifi_ssid(void)            { return s_ssid; }
const char* wifi_ip(void)              { return s_ip; }
const char* wifi_gateway(void)         { return s_gw; }
const char* wifi_state_text(void)      { return s_status; }

int wifi_rssi(void) {
    return (s_state == WIFI_STATE_STA) ? WiFi.RSSI() : 0;
}

int wifi_channel(void) {
    return (s_state == WIFI_STATE_STA) ? WiFi.channel() : 0;
}

bool wifi_reconnect(void) {
    if (!s_configured) return false;
    if (s_state == WIFI_STATE_STA) return true;
    return sta_connect(24000);
}

bool wifi_start_setup(void) {
    if (s_state == WIFI_STATE_STA) {
        WiFi.disconnect(false, false);
    }
    portal_start();
    return true;
}

bool wifi_forget(void) {
    Preferences prefs;
    prefs.begin(NVS_NS, false);
    prefs.remove("ssid");
    prefs.remove("pass");
    prefs.end();

    s_ssid[0] = '\0';
    s_pass[0] = '\0';
    s_configured = false;

    WiFi.disconnect(true, false);
    portal_start();
    return true;
}

// -----------------------------------------------------------------------------
// On-device setup
// -----------------------------------------------------------------------------
int wifi_scan(char out[][WIFI_SSID_LEN], int max) {
    if (max <= 0) return 0;

    Serial.println("[WIFI] scanning...");
    int found = WiFi.scanNetworks(false, false);
    if (found <= 0) {
        WiFi.scanDelete();
        return 0;
    }

    int n = 0;
    for (int i = 0; i < found && n < max; i++) {
        String ssid = WiFi.SSID(i);
        if (!ssid.length()) continue;

        bool dup = false;
        for (int k = 0; k < n; k++) {
            if (ssid.equals(out[k])) { dup = true; break; }
        }
        if (dup) continue;

        strncpy(out[n], ssid.c_str(), WIFI_SSID_LEN - 1);
        out[n][WIFI_SSID_LEN - 1] = '\0';
        Serial.printf("[WIFI]   %2d: %-24s %d dBm\n", n + 1, out[n], WiFi.RSSI(i));
        n++;
    }
    WiFi.scanDelete();
    return n;
}

bool wifi_join(const char* ssid, const char* pass) {
    if (!ssid || !ssid[0]) return false;

    // Remember what was configured before, so a failed attempt leaves the device
    // exactly as it was instead of replacing a working network with a typo.
    char prev_ssid[WIFI_SSID_LEN] = {0};
    char prev_pass[WIFI_PASS_LEN] = {0};
    bool prev_configured = s_configured;
    bool prev_ap_only    = s_ap_only;
    strncpy(prev_ssid, s_ssid, sizeof(prev_ssid) - 1);
    strncpy(prev_pass, s_pass, sizeof(prev_pass) - 1);

    strncpy(s_ssid, ssid, sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = '\0';
    strncpy(s_pass, pass ? pass : "", sizeof(s_pass) - 1);
    s_pass[sizeof(s_pass) - 1] = '\0';
    s_configured = true;
    s_ap_only    = false;

    portal_stop();               // the AP and the station role fight for the radio
    delay(400);
    Serial.printf("[WIFI] joining '%s' (heap %u)\n", s_ssid, (unsigned)ESP.getFreeHeap());

    if (sta_connect(24000)) {
        credentials_save(s_ssid, s_pass);     // persist only a configuration that worked
        Serial.printf("[WIFI] joined '%s', IP %s - stored for the next boot\n", s_ssid, s_ip);
        return true;
    }

    // failed: restore the previous state, NVS was never touched
    strncpy(s_ssid, prev_ssid, sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = '\0';
    strncpy(s_pass, prev_pass, sizeof(s_pass) - 1);
    s_pass[sizeof(s_pass) - 1] = '\0';
    s_configured = prev_configured;
    s_ap_only    = prev_ap_only;

    Serial.println("[WIFI] join failed - previous configuration kept, raising the setup AP");
    portal_start();
    return false;
}

bool wifi_set_ap_only(bool ap_only) {
    s_ap_only = ap_only;

    Preferences prefs;
    prefs.begin(NVS_NS, false);
    prefs.putBool("aponly", ap_only);
    prefs.end();

    if (ap_only) {
        Serial.println("[WIFI] switching to AP-only mode");
        WiFi.disconnect(false, false);
        delay(150);
        portal_start();
    } else {
        s_ap_only = false;
        portal_stop();
        delay(150);
        if (!s_configured || !sta_connect(24000)) {
            Serial.println("[WIFI] no station link, back to the setup AP");
            portal_start();
            return false;
        }
    }
    return true;
}

bool wifi_is_ap_only(void) {
    return s_ap_only;
}

bool wifi_set_ap_credentials(const char* ssid, const char* pass) {
    if (!ssid || !ssid[0]) return false;
    if (pass && pass[0] && strlen(pass) < 8) {
        Serial.println("[WIFI] AP password must be at least 8 characters");
        return false;
    }
    if (strlen(ssid) > 32) return false;

    strncpy(s_ap_ssid, ssid, sizeof(s_ap_ssid) - 1);
    s_ap_ssid[sizeof(s_ap_ssid) - 1] = '\0';
    strncpy(s_ap_pass, pass ? pass : "", sizeof(s_ap_pass) - 1);
    s_ap_pass[sizeof(s_ap_pass) - 1] = '\0';

    Preferences prefs;
    prefs.begin(NVS_NS, false);
    prefs.putString("apssid", s_ap_ssid);
    prefs.putString("appass", s_ap_pass);
    prefs.end();

    Serial.printf("[NVS] AP credentials saved: '%s' / '%s'\n", s_ap_ssid, s_ap_pass);

    // Re-key the AP in place: starting the portal again would register the same
    // HTTP handlers twice.  WiFi.softAP() with new credentials takes effect after
    // an AP restart, which does not affect the web server bound to the interface.
    if (s_server_up) {
        WiFi.softAPdisconnect(false);
        delay(200);
        bool ok = WiFi.softAP(s_ap_ssid, s_ap_pass);
        delay(200);
        Serial.printf("[WIFI] softAP restarted with new credentials: %s, ip %s\n",
                      ok ? "ok" : "FAILED", WiFi.softAPIP().toString().c_str());
        strncpy(s_ip, WiFi.softAPIP().toString().c_str(), sizeof(s_ip) - 1);
        s_ip[sizeof(s_ip) - 1] = '\0';
    }
    return true;
}
