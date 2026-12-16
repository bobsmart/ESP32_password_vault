#include "web_ui.h"
#include "vault_port.h"
#include "vault.h"
#include "wifi_portal.h"

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <esp_random.h>
#include <string.h>

// -----------------------------------------------------------------------------
// Session: a browser must unlock the vault itself, even when the touchscreen has
// it open. One token at a time, idle-expiring.
// -----------------------------------------------------------------------------
static const uint32_t SESSION_IDLE_MS = 10UL * 60UL * 1000UL;

static WebServer s_srv(80);
static char      s_token[17]    = {0};
static uint32_t  s_token_ms     = 0;
static bool      s_routes_done  = false;   // handlers registered
static bool      s_listening    = false;   // socket bound (needs lwIP)

static void session_start(void) {
    uint32_t r[2] = { esp_random(), esp_random() };
    snprintf(s_token, sizeof(s_token), "%08x%08x", (unsigned)r[0], (unsigned)r[1]);
    s_token_ms = millis();
}

static void session_stop(void) {
    memset(s_token, 0, sizeof(s_token));
    s_token_ms = 0;
}

// The token travels in a cookie AND may be carried in the URL (?t=) / form body.
// Browsers that refuse cookies on a bare IP (or an old cached header) then still
// work, and every generated link keeps the session alive.
static String qs(void) {
    return s_token[0] ? ("?t=" + String(s_token)) : String("");
}

static bool session_ok(void) {
    if (!s_token[0]) return false;
    if (!vault_is_unlocked()) return false;
    if (millis() - s_token_ms > SESSION_IDLE_MS) {
        session_stop();
        return false;
    }

    String got;

    String cookie = s_srv.header("Cookie");
    int at = cookie.indexOf("vs=");
    if (at >= 0) {
        got = cookie.substring(at + 3);
        int semi = got.indexOf(';');
        if (semi >= 0) got = got.substring(0, semi);
        got.trim();
    }

    if (got != s_token && s_srv.hasArg("t")) got = s_srv.arg("t");

    if (got != s_token) {
        Serial.printf("[WEB]   auth failed (cookie '%s', t '%s')\n",
                      cookie.length() ? cookie.c_str() : "", s_srv.arg("t").c_str());
        return false;
    }

    s_token_ms = millis();      // sliding expiry
    vault_touch();              // browser activity counts as activity for auto-lock
    return true;
}

// -----------------------------------------------------------------------------
// HTML helpers
// -----------------------------------------------------------------------------
static String esc(const String& in) {
    String out;
    out.reserve(in.length() + 8);
    for (size_t i = 0; i < in.length(); i++) {
        char c = in[i];
        switch (c) {
            case '<': out += "&lt;";  break;
            case '>': out += "&gt;";  break;
            case '&': out += "&amp;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default:  out += c;
        }
    }
    return out;
}

// A browser form makes no requests while you type, so the 120 s vault auto-lock used
// to close the vault underneath an open editor: the POST that followed failed the
// session check, the change was dropped and the login page appeared. Pages that have a
// session now ping every 25 s - but only while the tab is visible, so switching away
// (or closing it) lets the auto-lock do its job.
static String keepalive(void) {
    if (!s_token[0]) return String();
    String s = "<script>(function(){var u='/ping";
    s += qs();
    s += "';setInterval(function(){"
         "if(document.visibilityState==='visible')"
         "fetch(u,{credentials:'same-origin',cache:'no-store'});"
         "},25000);})();</script>";
    return s;
}

static String head(const String& title) {
    String h;
    h += F("<!doctype html><html><head><meta charset='utf-8'>"
           "<meta name='viewport' content='width=device-width,initial-scale=1'>"
           "<title>");
    h += title;
    h += F("</title><style>"
           ":root{color-scheme:dark}"
           "body{font-family:system-ui,-apple-system,sans-serif;margin:0;padding:14px;"
           "background:#101014;color:#e8e8f0;font-size:16px}"
           "h1{font-size:1.15rem;color:#00e5ff;margin:0 0 12px}"
           "h2{font-size:.95rem;color:#8888aa;margin:18px 0 6px;font-weight:600}"
           "a{color:#00e5ff;text-decoration:none}"
           ".nav{display:flex;gap:10px;margin-bottom:14px;flex-wrap:wrap}"
           ".nav a{padding:8px 12px;background:#1a1a22;border:1px solid #333344;border-radius:8px}"
           ".card{background:#1a1a22;border:1px solid #333344;border-radius:10px;"
           "padding:12px;margin:0 0 10px}"
           ".row{display:flex;justify-content:space-between;gap:10px;align-items:baseline}"
           ".name{font-weight:600}"
           ".num{color:#3ba9ff;font-weight:600}"
           ".user{color:#8888aa;font-size:.9rem;word-break:break-all}"
           ".actions{display:flex;gap:8px;margin-top:8px;flex-wrap:wrap}"
           "input,textarea{width:100%;box-sizing:border-box;padding:11px;margin:5px 0;"
           "border-radius:8px;border:1px solid #333344;background:#0c0c10;color:#e8e8f0;"
           "font-size:16px;font-family:inherit}"
           "textarea{min-height:64px}"
           "button,.btn{display:inline-block;padding:12px 16px;border-radius:8px;border:0;"
           "background:#00e5ff;color:#001014;font-size:16px;font-weight:600;cursor:pointer;"
           "text-align:center}"
           ".btn.small{padding:8px 12px;font-size:14px}"
           ".btn.grey{background:#2a2a36;color:#e8e8f0}"
           ".btn.red{background:#ff5555;color:#200000}"
           ".msg{padding:10px;border-radius:8px;background:#2a2a36;margin:0 0 12px}"
           ".msg.ok{border-left:4px solid #66dd88}"
           ".msg.err{border-left:4px solid #ff5555}"
           "label{color:#8888aa;font-size:.85rem}"
           "</style>");
    h += keepalive();
    h += F("</head><body>");
    return h;
}

// digits in blue, matching the panel (HTML-escaped)
static String digits_blue(const char* s) {
    String out;
    bool run = false;
    for (const char* p = s; p && *p; p++) {
        bool digit = (*p >= '0' && *p <= '9');
        if (digit && !run) { out += F("<span class='num'>"); run = true; }
        else if (!digit && run) { out += F("</span>"); run = false; }
        char c[2] = { *p, 0 };
        out += esc(c);
    }
    if (run) out += F("</span>");
    return out;
}

static String nav(bool session) {
    String n = "<div class='nav'><a href='/" + qs() + "'>Vault</a>"
               "<a href='/settings" + qs() + "'>Settings</a>"
               "<a href='/wifi" + qs() + "'>WiFi</a>";
    if (session) n += "<a href='/lock" + qs() + "'>Lock</a>";
    n += "</div>";
    return n;
}

// hidden field so POSTs stay authenticated without a cookie
static String token_field(void) {
    return "<input type='hidden' name='t' value='" + String(s_token) + "'>";
}

static void redirect(const char* to) {
    s_srv.sendHeader("Location", to);
    s_srv.send(302, "text/plain", "");
}

// -----------------------------------------------------------------------------
// Vault pages
// -----------------------------------------------------------------------------
static void page_unlock(const char* error) {
    bool exists = vault_exists();

    String p = head(exists ? "Unlock vault" : "Create vault");
    p += nav(false);
    p += exists ? F("<h1>Unlock the vault</h1>") : F("<h1>Create the vault</h1>");

    if (error && error[0]) {
        p += "<div class='msg err'>" + esc(error) + "</div>";
    } else if (s_srv.hasArg("expired")) {
        // reached when a form was posted after the vault had locked itself
        p += F("<div class='msg err'>The vault locked while you were away, so that change "
               "was not saved. Unlock and try again.</div>");
    }

    if (!vault_storage_ok()) {
        p += F("<div class='msg err'>No SD card detected. Insert a FAT32 card and reboot.</div>"
               "</body></html>");
        s_srv.send(200, "text/html", p);
        return;
    }

    if (exists) {
        p += F("<form method='POST' action='/unlock'>"
               "<label>Master password</label>"
               "<input name='pass' type='password' autofocus>"
               "<p><button type='submit'>Unlock</button></p></form>"
               "<p class='user'>This page is plain HTTP: on a shared network the password "
               "crosses the air unencrypted. Prefer the access-point mode or the touchscreen "
               "for the master password.</p>");
    } else {
        p += F("<form method='POST' action='/create'>"
               "<label>Choose a master password (min 6 characters)</label>"
               "<input name='pass' type='password' autofocus>"
               "<label>Repeat it</label>"
               "<input name='pass2' type='password'>"
               "<p><button type='submit'>Create vault</button></p></form>"
               "<p class='user'>The password is not stored anywhere. If it is lost the entries "
               "cannot be recovered. It is used to derive the AES-256 key (PBKDF2, seeded with "
               "a random salt), so the SD card file cannot be read without it.</p>");
    }

    p += F("</body></html>");
    s_srv.send(200, "text/html", p);
}

static void page_list(void) {
    String p = head("Vault");
    p += nav(true);
    p += F("<h1>Vault</h1>");

    int n = vault_count();
    if (n == 0) {
        p += F("<div class='msg'>No entries yet.</div>");
    }

    for (int i = 0; i < n; i++) {
        const vault_entry_t* e = vault_get(i);
        if (!e) break;

        p += "<div class='card'><div class='row'><div>"
             "<div class='name'>" + esc(e->name) + "</div>"
             "<div class='user'>" + esc(e->user[0] ? e->user : "-") + "</div>";
        if (e->note[0]) p += "<div class='user'>" + esc(e->note) + "</div>";
        p += "</div></div><div class='actions'>"
             "<a class='btn small grey' href='/edit" + qs() + "&id=" + String(i) + "'>Edit</a>"
             "<form method='POST' action='/delete' style='margin:0'>"
             + token_field() +
             "<input type='hidden' name='id' value='" + String(i) + "'>"
             "<button class='btn small red' type='submit'>Delete</button></form>"
             "</div></div>";
    }

    p += "<p><a class='btn' href='/new" + qs() + "'>+ New entry</a> "
         "<a class='btn grey' href='/import" + qs() + "'>Import / export</a> "
         "<a class='btn grey' href='/export.csv" + qs() + "'>CSV</a> "
         "<a class='btn grey' href='/export.json" + qs() + "'>JSON</a></p></body></html>";
    s_srv.send(200, "text/html", p);
}

static void page_form(int idx) {
    const vault_entry_t* e = (idx >= 0) ? vault_get(idx) : NULL;
    bool editing = (e != NULL);

    String p = head(editing ? "Edit entry" : "New entry");
    p += nav(true);
    p += editing ? F("<h1>Edit entry</h1>") : F("<h1>New entry</h1>");
    p += "<form method='POST' action='/save'>";
    p += token_field();

    if (editing) {
        p += "<input type='hidden' name='id' value='" + String(idx) + "'>";
    }

    p += F("<label>Name</label><input name='name' value='");
    p += editing ? esc(e->name) : "";
    p += F("' autofocus>");

    p += F("<label>Username</label><input name='user' value='");
    p += editing ? esc(e->user) : "";
    p += F("'>");

    p += F("<label>Password</label>"
           "<div style='display:flex;gap:8px;align-items:stretch'>"
           "<input name='pass' id='pw' type='password' style='flex:1' value='");
    p += editing ? esc(e->pass) : "";
    p += F("'>"
           // circular-arrow generator: fills the field, does not submit the form
           "<button type='button' class='btn small' title='generate a password' "
           "onclick='genPw()' style='font-size:1.15rem;padding:0 12px'>&#8635;</button>"
           "</div>"
           "<div class='card' style='padding:8px;margin:6px 0 10px'>"
           "<div style='display:flex;gap:10px;flex-wrap:wrap;align-items:center;"
           "font-size:.85rem'>"
           "<label style='margin:0'>length "
           "<input id='genlen' type='number' min='8' max='64' value='20' "
           "style='width:4.5rem;padding:4px'></label>"
           "<label style='margin:0'><input id='genL' type='checkbox' checked "
           "style='width:auto'> a-z</label>"
           "<label style='margin:0'><input id='genU' type='checkbox' checked "
           "style='width:auto'> A-Z</label>"
           "<label style='margin:0'><input id='genD' type='checkbox' checked "
           "style='width:auto'> 0-9</label>"
           "<label style='margin:0'><input id='genS' type='checkbox' checked "
           "style='width:auto'> !@#$</label>"
           "</div>"
           "<div id='genout' class='user' style='margin-top:6px'></div>"
           "</div>"
           "<label style='display:block;margin:2px 0 10px'>"
           "<input type='checkbox' style='width:auto' onchange=\""
           "document.getElementById('pw').type=this.checked?'text':'password'\"> show password"
           "</label>");

    if (editing && e->pass[0]) {
        // the same colour key as the panel: digits are blue
        p += F("<div class='card'><div class='row'><div class='name'>Password</div>"
               "<div class='user'>digits in blue</div></div><code>");
        p += digits_blue(e->pass);
        p += F("</code></div>");
    }

    p += F("<label>Notes</label><textarea name='note'>");
    p += editing ? esc(e->note) : "";
    p += F("</textarea>");

    p += "<p><button type='submit'>Save</button>"
         "&nbsp;<a class='btn grey' href='/" + qs() + "'>Cancel</a></p></form>";
    // the generator call must carry the session token, since a browser may drop the
    // cookie (the same reason every link here embeds ?t=)
    p += F("<script>");
    p += "var GENURL = '/generate" + qs() + (s_token[0] ? "&" : "?") + "';";
    p += F("function genPw(){"
           "var g=function(id){return document.getElementById(id);};"
           "var q=GENURL+'len='+encodeURIComponent(g('genlen').value||20)"
           "+'&l='+(g('genL').checked?1:0)+'&u='+(g('genU').checked?1:0)"
           "+'&d='+(g('genD').checked?1:0)+'&s='+(g('genS').checked?1:0);"
           "fetch(q,{credentials:'same-origin'}).then(function(r){return r.json();})"
           ".then(function(j){if(!j.password){alert(j.error||'generator failed');return;}"
           "var pw=g('pw');pw.value=j.password;pw.type='text';"
           "g('genout').textContent='generated: '+j.password;})"
           ".catch(function(e){alert('generator failed: '+e);});"
           "}</script>");
    p += F("</body></html>");
    s_srv.send(200, "text/html", p);
}

static void handle_root(void) {
    bool ok = session_ok();
    Serial.printf("[WEB] GET / session=%s unlocked=%s cookie='%s'\n",
                  ok ? "ok" : "none", vault_is_unlocked() ? "yes" : "no",
                  s_srv.header("Cookie").c_str());
    if (!ok) { page_unlock(NULL); return; }
    page_list();
}

static void handle_unlock(void) {
    String pass = s_srv.arg("pass");
    Serial.printf("[WEB] POST /unlock, password %u chars\n", (unsigned)pass.length());
    if (vault_unlock(pass.c_str())) {
        Serial.printf("[WEB] unlock ok, issuing a session cookie\n");
        session_start();
        String cookie = "vs=" + String(s_token) + "; Path=/; HttpOnly; SameSite=Lax";
        s_srv.sendHeader("Set-Cookie", cookie);
        String target = "/" + qs();
        redirect(target.c_str());
    } else {
        page_unlock("Wrong master password");
    }
}

static void handle_create(void) {
    String pass  = s_srv.arg("pass");
    String pass2 = s_srv.arg("pass2");

    if (pass.length() < VAULT_MASTER_MIN) {
        page_unlock("Master password must be at least 6 characters");
        return;
    }
    if (pass != pass2) {
        page_unlock("The two passwords do not match");
        return;
    }
    if (!vault_create(pass.c_str())) {
        page_unlock("Could not create the vault (SD card?)");
        return;
    }

    session_start();
    s_srv.sendHeader("Set-Cookie", "vs=" + String(s_token) + "; Path=/; HttpOnly; SameSite=Lax");
    String target = "/" + qs();
    redirect(target.c_str());
}

// Counts as activity for the session and the vault; see keepalive().
static void handle_ping(void) {
    if (!session_ok()) {
        s_srv.send(401, "text/plain", "");
        return;
    }
    s_srv.send(204, "text/plain", "");
}

static void handle_lock(void) {
    vault_lock();
    session_stop();
    redirect("/");
}

// (redirect targets elsewhere keep the current session token)

static void handle_new(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }
    page_form(-1);
}

static void handle_edit(void) {
    bool ok = session_ok();
    Serial.printf("[WEB] GET /edit?id=%s session=%s\n",
                  s_srv.arg("id").c_str(), ok ? "ok" : "none");
    if (!ok) { redirect("/?expired=1"); return; }
    int idx = s_srv.arg("id").toInt();
    if (!vault_get(idx)) { redirect("/"); return; }
    page_form(idx);
}

static void handle_save(void) {
    bool ok = session_ok();
    Serial.printf("[WEB] POST /save session=%s id=%s name='%s'\n",
                  ok ? "ok" : "none", s_srv.arg("id").c_str(), s_srv.arg("name").c_str());
    if (!ok) { redirect("/?expired=1"); return; }

    String name = s_srv.arg("name");
    String user = s_srv.arg("user");
    String pass = s_srv.arg("pass");
    String note = s_srv.arg("note");
    name.trim();

    if (!name.length()) { redirect("/"); return; }

    bool has_id = s_srv.hasArg("id");
    if (has_id) {
        int idx = s_srv.arg("id").toInt();

        // changing a password keeps the old one in the notes, so a rotation is not a
        // one-way door: the previous value stays recoverable in the ciphertext
        char old_pass[VAULT_PASS_LEN] = {0};
        const vault_entry_t* cur = vault_get(idx);
        if (cur) {
            strncpy(old_pass, cur->pass, sizeof(old_pass) - 1);
            old_pass[sizeof(old_pass) - 1] = '\0';
        }

        vault_entry_t e;
        memset(&e, 0, sizeof(e));
        strncpy(e.name, name.c_str(), sizeof(e.name) - 1);
        strncpy(e.user, user.c_str(), sizeof(e.user) - 1);
        strncpy(e.pass, pass.c_str(), sizeof(e.pass) - 1);
        strncpy(e.note, note.c_str(), sizeof(e.note) - 1);

        if (old_pass[0] && strcmp(old_pass, e.pass) != 0) {
            vport_append_password_history(e.note, sizeof(e.note), old_pass, 2);
            Serial.printf("[WEB] password rotated, previous value kept in the note\n");
        }

        vault_update(idx, &e);
    } else {
        vault_add(name.c_str(), user.c_str(), pass.c_str(), note.c_str());
    }

    redirect("/");
}

static void handle_delete(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }
    int idx = s_srv.arg("id").toInt();
    vault_remove(idx);
    redirect("/");
}

// -----------------------------------------------------------------------------
// Vault settings page — same actions as the display: change master password, lock
// -----------------------------------------------------------------------------
static void page_settings(const char* msg, bool ok) {
    String p = head("Vault settings");
    p += nav(true);
    p += F("<h1>Vault settings</h1>");

    if (msg && msg[0]) {
        p += "<div class='msg " + String(ok ? "ok" : "err") + "'>" + esc(msg) + "</div>";
    }

    p += F("<div class='card'><div class='row'><div class='name'>Entries</div>"
           "<div class='user'>");
    p += String(vault_count());
    p += F(" stored</div></div></div>");

    p += F("<h2>Change master password</h2>"
           "<form method='POST' action='/settings/master'>");
    p += token_field();
    p += F("<label>New master password (min 6 characters)</label>"
           "<input name='pass' type='password'>"
           "<label>Repeat it</label>"
           "<input name='pass2' type='password'>"
           "<p><button type='submit'>Change and re-encrypt</button></p></form>"
           "<p class='user'>The whole vault is re-encrypted with a new key: fresh salt, fresh "
           "PBKDF2 keys, fresh IV. If the write fails the previous password keeps working.</p>");

    // unlock PIN — the same option the display offers
    p += F("<h2>Unlock PIN</h2>");
    p += F("<div class='card'><div class='row'><div class='name'>6-digit PIN</div>"
           "<div class='user'>");
    p += F(vault_pin_enabled() ? "set - unlocks without typing the master password"
                               : "not set");
    p += F("</div></div></div>");
    p += F("<form method='POST' action='/settings/pin'>");
    p += token_field();
    p += F("<label>PIN (6 digits)</label><input name='pin' inputmode='numeric' "
           "pattern='[0-9]{6}' maxlength='6' type='password'>"
           "<label>Repeat the PIN</label><input name='pin2' inputmode='numeric' "
           "pattern='[0-9]{6}' maxlength='6' type='password'>"
           "<p><button type='submit'>Save PIN</button></p></form>");
    if (vault_pin_enabled()) {
        p += F("<form method='POST' action='/settings/pin/remove'>");
        p += token_field();
        p += F("<button class='btn red' type='submit'>Remove the PIN</button></form>");
    }
    p += F("<p class='user'>The PIN decrypts the vault keys, so it is only as strong as "
           "6 digits: PBKDF2 with 20 000 rounds slows each guess, and five wrong attempts "
           "delete the PIN file. Changing the master password clears it too.</p>");

    p += F("<h2>Import / export</h2><p>"
           "<a class='btn' href='/import'>Import or download CSV / JSON</a></p>");

    p += F("<h2>Lock</h2><form method='POST' action='/lock'>");
    p += token_field();
    p += F("<button class='btn red' type='submit'>Lock the vault</button></form>");

    p += F("</body></html>");
    s_srv.send(200, "text/html", p);
}

static void handle_settings(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }
    page_settings(NULL, true);
}

static void handle_settings_master(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }

    String p1 = s_srv.arg("pass");
    String p2 = s_srv.arg("pass2");

    Serial.printf("[WEB] POST /settings/master (%u chars)\n", (unsigned)p1.length());

    if (p1.length() < VAULT_MASTER_MIN) {
        page_settings("New password must be at least 6 characters", false);
        return;
    }
    if (p1 != p2) {
        page_settings("The two passwords do not match", false);
        return;
    }
    if (!vault_change_master(p1.c_str())) {
        page_settings(vault_last_error(), false);
        return;
    }
    page_settings("Master password changed, vault re-encrypted", true);
}

static void handle_settings_pin(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }

    String pin = s_srv.arg("pin");
    String pin2 = s_srv.arg("pin2");

    Serial.printf("[WEB] POST /settings/pin (%u chars)\n", (unsigned)pin.length());

    if ((int)pin.length() != VAULT_PIN_LEN) {
        page_settings("The PIN must be exactly 6 digits", false);
        return;
    }
    for (unsigned i = 0; i < pin.length(); i++) {
        if (pin[i] < '0' || pin[i] > '9') {
            page_settings("The PIN must be digits only", false);
            return;
        }
    }
    if (pin != pin2) {
        page_settings("The two PINs do not match", false);
        return;
    }
    if (!vault_pin_set(pin.c_str())) {
        page_settings(vault_last_error(), false);
        return;
    }
    page_settings("Unlock PIN saved - the display now unlocks with it", true);
}

static void handle_settings_pin_remove(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }
    Serial.println("[WEB] POST /settings/pin/remove");
    if (!vault_pin_clear()) {
        page_settings("Could not remove the PIN file", false);
        return;
    }
    page_settings("Unlock PIN removed - master password only", true);
}

// -----------------------------------------------------------------------------
// Import / export (CSV and JSON)
//
// Export streams one row at a time so a full vault never has to sit in a single
// String; import parses into a heap buffer, then appends and saves once.
// -----------------------------------------------------------------------------
static void export_csv(void) {
    int n = vault_count();
    Serial.printf("[WEB] GET /export.csv (%d entries)\n", n);

    s_srv.setContentLength(CONTENT_LENGTH_UNKNOWN);
    s_srv.sendHeader("Content-Disposition", "attachment; filename=\"vault.csv\"");
    s_srv.send(200, "text/csv", "");
    s_srv.sendContent("name,username,password,note\r\n");

    for (int i = 0; i < n; i++) {
        const vault_entry_t* e = vault_get(i);
        if (!e) break;
        char row[640];
        int len = vport_format_csv_row(e, row, sizeof(row));
        if (len < 0) break;
        String line(row);
        line += "\r\n";
        s_srv.sendContent(line);
    }
    s_srv.sendContent("");          // end the chunked response
}

static void export_json(void) {
    int n = vault_count();
    Serial.printf("[WEB] GET /export.json (%d entries)\n", n);

    s_srv.setContentLength(CONTENT_LENGTH_UNKNOWN);
    s_srv.sendHeader("Content-Disposition", "attachment; filename=\"vault.json\"");
    s_srv.send(200, "application/json", "");
    s_srv.sendContent("[\n");

    for (int i = 0; i < n; i++) {
        const vault_entry_t* e = vault_get(i);
        if (!e) break;
        char row[768];
        int len = vport_format_json_row(e, row, sizeof(row));
        if (len < 0) break;
        String line(row);
        line += (i + 1 < n) ? ",\n" : "\n";
        s_srv.sendContent(line);
    }
    s_srv.sendContent("]\n");
    s_srv.sendContent("");
}

// JSON string body for a value (escapes backslash, quote and control characters).
// HTML escaping (esc()) must not be used here: it would turn & or < inside a
// password into &amp; / &lt; and the field would receive the wrong value.
static String json_str(const char* in) {
    String out;
    for (const char* p = in; p && *p; p++) {
        unsigned char c = (unsigned char)*p;
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c;
                }
        }
    }
    return out;
}

// -----------------------------------------------------------------------------
// Password generator
//
// The device generates (esp_fill_random + rejection sampling in vault_port.cpp) so
// there is one implementation to test; the page just asks for a value.
// -----------------------------------------------------------------------------
static void handle_generate(void) {
    if (!session_ok()) {
        s_srv.send(401, "application/json", "{\"error\":\"locked\"}");
        return;
    }

    int len = s_srv.hasArg("len") ? s_srv.arg("len").toInt() : 20;
    unsigned classes = 0;
    if (!s_srv.hasArg("l") || s_srv.arg("l") == "1") classes |= VP_CLASS_LOWER;
    if (!s_srv.hasArg("u") || s_srv.arg("u") == "1") classes |= VP_CLASS_UPPER;
    if (!s_srv.hasArg("d") || s_srv.arg("d") == "1") classes |= VP_CLASS_DIGIT;
    if (!s_srv.hasArg("s") || s_srv.arg("s") == "1") classes |= VP_CLASS_SPECIAL;

    char pw[VP_PASS_MAX + 1];
    int n = vport_generate_password(pw, sizeof(pw), len, classes, esp_random);
    if (n < 0) {
        s_srv.send(400, "application/json", "{\"error\":\"bad length or no character class\"}");
        return;
    }

    Serial.printf("[WEB] generated a %d character password (classes 0x%x)\n", n, classes);
    String body = "{\"password\":\"" + json_str(pw) + "\",\"length\":" + String(n) + "}";
    s_srv.send(200, "application/json", body);
}

static void handle_export_csv(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }
    export_csv();
}

static void handle_export_json(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }
    export_json();
}

static const char* IMPORT_FORM =
    "<h2>Import</h2>"
    "<form method='POST' action='/import'>%TOKEN%"
    "<p class='user'>Paste a CSV with the columns name,username,password,note "
    "(a header row is optional) or a JSON array such as "
    "<code>[{\"name\":\"GitHub\",\"username\":\"me\",\"password\":\"x\",\"note\":\"\"}]</code>. "
    "The format is detected automatically.</p>"
    "<textarea name='data' rows='10' spellcheck='false' "
    "placeholder='name,username,password,note&#10;GitHub,octocat,hunter2,work'></textarea>"
    "<p><button type='submit'>Import</button> "
    "<a class='btn grey' href='/%Q%'>Cancel</a></p></form>";

static String import_form(void) {
    String p = head("Import");
    p += nav(true);
    p += F("<h1>Import / export</h1>");
    p += "<div class='card'><div class='row'><div class='name'>Export</div>"
         "<div class='user'>";
    p += String(vault_count());
    p += F(" entries</div></div><p>"
           "<a class='btn' href='/export.csv'>Download CSV</a> "
           "<a class='btn' href='/export.json'>Download JSON</a></p>"
           "<p class='user'>Both files are produced in RAM from the unlocked vault and are "
           "plaintext: treat them like the passwords themselves and delete them after use.</p></div>");

    String f = IMPORT_FORM;
    f.replace("%TOKEN%", token_field());
    f.replace("%Q%", qs());
    p += f;
    p += F("</body></html>");
    return p;
}

static void handle_import_page(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }
    s_srv.send(200, "text/html", import_form());
}

static void handle_import_post(void) {
    if (!session_ok()) { redirect("/?expired=1"); return; }

    String text = s_srv.arg("data");
    if (!text.length()) text = s_srv.arg("plain");     // raw POST from curl & co
    if (!text.length()) {
        String p = head("Import");
        p += nav(true);
        p += F("<h1>Import</h1><div class='msg err'>nothing to import - paste some "
               "text or POST the file body</div>");
        p += F("<p><a class='btn grey' href='/import'>Back</a></p></body></html>");
        s_srv.send(400, "text/html", p);
        return;
    }

    vault_entry_t* tmp = (vault_entry_t*)calloc(VAULT_MAX_ENTRIES, sizeof(vault_entry_t));
    if (!tmp) {
        s_srv.send(500, "text/plain", "out of memory");
        return;
    }

    bool json = vport_looks_like_json(text.c_str());
    int parsed = json ? vport_parse_json(text.c_str(), tmp, VAULT_MAX_ENTRIES)
                      : vport_parse_csv(text.c_str(), tmp, VAULT_MAX_ENTRIES);

    Serial.printf("[WEB] POST /import %s, %u bytes -> %d entries\n",
                  json ? "json" : "csv", (unsigned)text.length(), parsed);

    int added = 0;
    if (parsed > 0) added = vault_import_append(tmp, parsed);
    free(tmp);

    String p = head("Import");
    p += nav(true);
    p += F("<h1>Import</h1>");

    if (parsed < 0) {
        p += F("<div class='msg err'>The input is neither CSV nor JSON. Expecting columns "
               "name,username,password,note or an array of objects.</div>");
    } else if (parsed == 0) {
        p += F("<div class='msg err'>No entries found in that text.</div>");
    } else {
        p += "<div class='msg ok'>Imported ";
        p += String(added);
        p += F(" of ");
        p += String(parsed);
        p += F(" entries.</div>");
        if (added < parsed) {
            p += F("<div class='msg err'>The vault is full: 64 entries maximum, nothing "
                   "beyond that was stored.</div>");
        }
    }

    p += F("<p><a class='btn' href='/'>Vault</a> "
           "<a class='btn grey' href='/import'>Import again</a></p></body></html>");
    s_srv.send(200, "text/html", p);
}

// -----------------------------------------------------------------------------
// WiFi page
// -----------------------------------------------------------------------------
static void page_wifi(const char* msg) {
    String p = head("WiFi");
    p += nav(vault_is_unlocked());
    p += F("<h1>Network</h1>");

    if (msg && msg[0]) p += "<div class='msg ok'>" + esc(msg) + "</div>";

    if (wifi_state() == WIFI_STATE_STA) {
        p += "<div class='card'><div class='name'>" + esc(wifi_ssid()) + "</div>"
             "<div class='user'>IP " + esc(wifi_ip()) + " &middot; GW " + esc(wifi_gateway()) +
             " &middot; ch " + String(wifi_channel()) + " &middot; " + String(wifi_rssi()) +
             " dBm</div></div>";
    } else {
        p += "<div class='card'><div class='name'>Access point mode</div>"
             "<div class='user'>SSID " + esc(wifi_ap_ssid()) + " &middot; password " +
             esc(wifi_ap_pass()) + "</div></div>";
    }

    // mode toggle, same as the "AP mode" row on the display
    p += F("<h2>Mode</h2><form method='POST' action='/wifi/mode'>");
    p += token_field();
    if (wifi_is_ap_only()) {
        p += F("<div class='card'><div class='row'><div class='name'>Access point only</div>"
               "<div class='user'>stored network is not used</div></div>"
               "<button class='btn small' type='submit'>Rejoin the saved network</button></div>");
    } else {
        p += F("<div class='card'><div class='row'><div class='name'>Station mode</div>"
               "<div class='user'>joining a network when one is saved</div></div>"
               "<button class='btn small' type='submit'>Stay in AP mode</button></div>");
    }
    p += F("</form>");

    p += F("<h2>Join a network</h2>");
    static char ssids[16][WIFI_SSID_LEN];
    int count = wifi_scan(ssids, 16);

    if (count <= 0) {
        p += F("<div class='msg'>No networks found.</div>");
    } else {
        for (int i = 0; i < count; i++) {
            p += "<form method='POST' action='/wifi/join' style='margin:0 0 8px'>"
                 "<input type='hidden' name='ssid' value='" + esc(ssids[i]) + "'>"
                 "<div class='card'><div class='row'><div class='name'>" + esc(ssids[i]) +
                 "</div></div>"
                 "<input name='pass' type='password' placeholder='WiFi password'>"
                 "<button class='btn small' type='submit'>Connect</button></div></form>";
        }
    }

    p += F("<h2>Set up the access point</h2>"
           "<form method='POST' action='/wifi/ap'>"
           "<label>AP name</label><input name='ssid' value='");
    p += esc(wifi_ap_ssid());
    p += F("'><label>AP password (8+ characters)</label><input name='pass' value='");
    p += esc(wifi_ap_pass());
    p += F("'><p><button type='submit'>Update access point</button></p></form>");

    p += F("<h2>Forget the saved network</h2>"
           "<form method='POST' action='/wifi/forget'>"
           "<button class='btn red' type='submit'>Forget and restart the access point</button>"
           "</form>");

    p += F("</body></html>");
    s_srv.send(200, "text/html", p);
}

static void handle_wifi(void) {
    page_wifi(NULL);
}

static void handle_wifi_join(void) {
    String ssid = s_srv.arg("ssid");
    String pass = s_srv.arg("pass");
    ssid.trim();

    if (!ssid.length()) { page_wifi("No network name given"); return; }

    // Answer before associating: the AP (and this request) is about to go away.
    String p = head("Connecting");
    p += nav(false);
    p += "<h1>Connecting</h1><div class='msg ok'>Saved attempt for <b>" + esc(ssid) +
         "</b>. The access point is stopping now; if the join works the device answers on its "
         "new address, otherwise the access point comes back.</div></body></html>";
    s_srv.send(200, "text/html", p);
    s_srv.client().flush();
    delay(400);

    bool ok = wifi_join(ssid.c_str(), pass.c_str());
    Serial.printf("[WEB] join '%s' -> %s\n", ssid.c_str(), ok ? "connected" : "failed");
}

static void handle_wifi_ap(void) {
    String ssid = s_srv.arg("ssid");
    String pass = s_srv.arg("pass");
    ssid.trim();

    if (!wifi_set_ap_credentials(ssid.c_str(), pass.c_str())) {
        page_wifi("AP password must be 8+ characters, and the name cannot be empty");
        return;
    }
    page_wifi("Access point updated - reconnect with the new credentials");
}

static void handle_wifi_mode(void) {
    bool to_ap_only = !wifi_is_ap_only();

    String p = head("Switching");
    p += nav(false);
    p += F("<h1>Switching mode</h1><div class='msg ok'>");
    p += to_ap_only ? F("Staying in access point mode. The station link is being dropped; "
                        "reconnect to the access point to reach this page again.")
                    : F("Rejoining the saved network. If it works the device answers on its "
                        "LAN address, otherwise the access point comes back.");
    p += F("</div></body></html>");
    s_srv.send(200, "text/html", p);
    s_srv.client().flush();
    delay(400);

    Serial.printf("[WEB] switching to %s\n", to_ap_only ? "AP only" : "station");
    wifi_set_ap_only(to_ap_only);
}

static void handle_wifi_forget(void) {
    wifi_forget();
    page_wifi("Saved network removed - the access point is back up");
}

// -----------------------------------------------------------------------------
// Public
// -----------------------------------------------------------------------------
// Registering handlers is harmless at boot; opening the listening socket is not.
// Calling socket() before tcpip_init() passes a null mutex to the FreeRTOS queue
// API and aborts the device:
//   assert failed: xQueueSemaphoreTake queue.c:1709 (( pxQueue ))
// So the bind happens from web_ui_loop() as soon as an interface is up.
static void register_routes(void) {
    if (s_routes_done) return;

    s_srv.on("/",        HTTP_GET,  handle_root);
    s_srv.on("/unlock",  HTTP_POST, handle_unlock);
    s_srv.on("/create",  HTTP_POST, handle_create);
    s_srv.on("/ping",    HTTP_GET,  handle_ping);
    s_srv.on("/lock",    HTTP_GET,  handle_lock);
    s_srv.on("/new",     HTTP_GET,  handle_new);
    s_srv.on("/edit",    HTTP_GET,  handle_edit);
    s_srv.on("/save",    HTTP_POST, handle_save);
    s_srv.on("/delete",  HTTP_POST, handle_delete);

    s_srv.on("/settings",        HTTP_GET,  handle_settings);
    s_srv.on("/settings/master", HTTP_POST, handle_settings_master);
    s_srv.on("/settings/pin",        HTTP_POST, handle_settings_pin);
    s_srv.on("/settings/pin/remove", HTTP_POST, handle_settings_pin_remove);

    s_srv.on("/generate",    HTTP_GET,  handle_generate);

    s_srv.on("/export.csv",  HTTP_GET,  handle_export_csv);
    s_srv.on("/export.json", HTTP_GET,  handle_export_json);
    s_srv.on("/import",      HTTP_GET,  handle_import_page);
    s_srv.on("/import",      HTTP_POST, handle_import_post);
    s_srv.on("/lock",            HTTP_POST, handle_lock);

    s_srv.on("/wifi",        HTTP_GET,  handle_wifi);
    s_srv.on("/wifi/mode",   HTTP_POST, handle_wifi_mode);
    s_srv.on("/wifi/join",   HTTP_POST, handle_wifi_join);
    s_srv.on("/wifi/ap",     HTTP_POST, handle_wifi_ap);
    s_srv.on("/wifi/forget", HTTP_POST, handle_wifi_forget);

    s_srv.onNotFound([]() {
        s_srv.sendHeader("Location", "/");
        s_srv.send(302, "text/plain", "");
    });

    s_routes_done = true;
}

void web_ui_begin(void) {
    register_routes();
}

void web_ui_loop(void) {
    register_routes();

    if (!s_listening) {
        // the radio must be initialised and an interface must have an address
        if (WiFi.getMode() == WIFI_MODE_NULL) return;

        bool sta_up = (WiFi.status() == WL_CONNECTED);
        bool ap_up  = wifi_ap_running();
        if (!sta_up && !ap_up) return;

        s_srv.begin();
        s_listening = true;
        Serial.printf("[WEB] management interface listening on port 80 (%s)\n",
                      ap_up ? "AP mode" : "station");
        return;
    }

    s_srv.handleClient();
}
