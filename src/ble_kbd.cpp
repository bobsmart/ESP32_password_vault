#include "ble_kbd.h"
#include "hid_map.h"
#include "hid_report_map.h"
#include "vault.h"

#include <Arduino.h>
#include <esp_mac.h>
#include <NimBLEDevice.h>
#include <NimBLEHIDDevice.h>

#include <string.h>

// -----------------------------------------------------------------------------
// HID report descriptor: boot-style keyboard, 8-byte input report
//   byte 0: modifier bitmap, byte 1: reserved, bytes 2..7: up to six key codes
// -----------------------------------------------------------------------------
// descriptor lives in include/hid_report_map.h (host-tested)

static NimBLEServer*         s_server = nullptr;
static NimBLEHIDDevice*      s_hid    = nullptr;
static NimBLECharacteristic* s_input  = nullptr;   // 0x2A4D input report (notify)
static NimBLECharacteristic* s_boot   = nullptr;   // 0x2A22 boot keyboard input
static volatile bool         s_connected = false;
static volatile bool         s_typing    = false;
static volatile bool         s_subscribed = false;   // host enabled notifications
static volatile bool         s_encrypted  = false;   // link is paired/encrypted
static int                   s_notify_fails = 0;

bool ble_kbd_is_connected(void) { return s_connected; }

// -----------------------------------------------------------------------------
// GAP callbacks
// -----------------------------------------------------------------------------
class ServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* srv, NimBLEConnInfo& info) override {
        (void)srv;
        s_connected  = true;
        s_encrypted  = info.isEncrypted();
        s_subscribed = false;
        s_notify_fails = 0;
        Serial.printf("[BT] host connected: %s mtu %u encrypted %s bonded %s\n",
                      info.getAddress().toString().c_str(), (unsigned)info.getMTU(),
                      info.isEncrypted() ? "yes" : "no", info.isBonded() ? "yes" : "no");

        // Nothing in the HID service marks an attribute as requiring encryption, so
        // NimBLE never initiates pairing on its own and the link stays unencrypted -
        // hosts then refuse to subscribe to the input report. Ask for it explicitly.
        int rc = 0;
        bool pairing = NimBLEDevice::startSecurity(info.getConnHandle(), &rc);
        Serial.printf("[BT] pairing request sent: %s (rc %d)\n", pairing ? "yes" : "no", rc);
    }

    void onAuthenticationComplete(NimBLEConnInfo& info) override {
        s_encrypted = info.isEncrypted();
        Serial.printf("[BT] pairing %s (encrypted %s, bonded %s)\n",
                      info.isEncrypted() ? "complete" : "FAILED",
                      info.isEncrypted() ? "yes" : "no",
                      info.isBonded() ? "yes" : "no");
    }

    void onDisconnect(NimBLEServer* srv, NimBLEConnInfo& info, int reason) override {
        (void)srv;
        (void)info;
        s_connected  = false;
        s_subscribed = false;
        s_encrypted  = false;
        Serial.printf("[BT] host disconnected (reason %d), advertising again\n", reason);
        NimBLEDevice::getAdvertising()->start();
    }
};

// A host that recognises the HID service writes 1 to the input report's CCCD.
// Without that subscription every notify() is silently dropped, which looks
// exactly like "the keyboard types nothing".
class InputCallbacks : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic* chr, NimBLEConnInfo& info, uint16_t subValue) override {
        (void)chr;
        (void)info;
        s_subscribed = (subValue & 0x0001) != 0;
        Serial.printf("[BT] host %s notifications (subValue 0x%04x)\n",
                      s_subscribed ? "enabled" : "disabled", subValue);
    }
};

// -----------------------------------------------------------------------------
// report sending (only from the typing task, so reports never interleave)
// -----------------------------------------------------------------------------
static void send_report(uint8_t modifier, uint8_t keycode) {
    uint8_t down[HID_INPUT_REPORT_BYTES] = { modifier, 0, keycode, 0, 0, 0, 0, 0 };
    uint8_t up[HID_INPUT_REPORT_BYTES]   = { 0 };

    // Hosts drop reports that arrive faster than they poll, and a report cannot be
    // delivered before the host has subscribed to the input report.
    // Report protocol hosts read 0x2A4D, boot-protocol hosts read 0x2A22; keeping
    // both up to date means either connection style works.
    if (s_input) {
        s_input->setValue(down, sizeof(down));
        if (!s_input->notify() && s_notify_fails < 4) {
            s_notify_fails++;
            Serial.printf("[BT] report not delivered (subscribed %s, encrypted %s, fails %d)\n",
                          s_subscribed ? "yes" : "no", s_encrypted ? "yes" : "no",
                          s_notify_fails);
        }
    }
    if (s_boot) {
        s_boot->setValue(down, sizeof(down));
        s_boot->notify();
    }
    vTaskDelay(pdMS_TO_TICKS(12));

    if (s_input) {
        s_input->setValue(up, sizeof(up));
        s_input->notify();
    }
    if (s_boot) {
        s_boot->setValue(up, sizeof(up));
        s_boot->notify();
    }
    vTaskDelay(pdMS_TO_TICKS(12));
}

static void type_string(const char* s) {
    for (const char* p = s; p && *p; p++) {
        uint8_t key = 0, mod = 0;
        if (!hid_map_ascii(*p, &key, &mod)) {
            Serial.printf("[BT] '%c' (0x%02X) has no key on a US layout, skipped\n",
                          *p, (unsigned char)*p);
            continue;
        }
        send_report(mod, key);
    }
}

// -----------------------------------------------------------------------------
// worker: everything radio-bound happens here, never in the LVGL task
// -----------------------------------------------------------------------------
typedef struct {
    uint8_t op;                       // 0 = credentials, 1 = single tap, 2 = one field
    uint8_t key;
    uint8_t mod;
    char user[VAULT_USER_LEN];
    char pass[VAULT_PASS_LEN];
} kb_job_t;

static QueueHandle_t s_queue = nullptr;

static void kb_task(void* arg) {
    (void)arg;
    kb_job_t job;

    for (;;) {
        if (xQueueReceive(s_queue, &job, portMAX_DELAY) != pdTRUE) continue;

        s_typing = true;

        if (!s_connected) {
            Serial.println("[BT] not connected, nothing typed");
        } else if (job.op == 1) {
            Serial.printf("[BT] tapping key 0x%02X\n", job.key);
            send_report(job.mod, job.key);
        } else if (job.op == 2) {
            Serial.printf("[BT] typing one field, %u characters\n", (unsigned)strlen(job.user));
            type_string(job.user);
            Serial.println("[BT] done");
        } else if (!job.pass[0] && !job.user[0]) {
            Serial.println("[BT] empty request, nothing typed");
        } else {
            // the host may still be discovering services: wait (briefly) for the
            // notification subscription instead of dropping the keystrokes
            // first connect: pairing + service discovery + CCCD write can take a few
            // seconds, so wait rather than dropping the keystrokes
            for (int i = 0; i < 300 && s_connected && !s_subscribed; i++) {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            if (!s_subscribed) {
                Serial.println("[BT] host never subscribed to the report - nothing can be typed");
            }
            Serial.printf("[BT] typing %u + TAB + %u characters\n",
                          (unsigned)strlen(job.user), (unsigned)strlen(job.pass));
            type_string(job.user);
            send_report(HID_MOD_NONE, HID_KEY_TAB);
            type_string(job.pass);
            Serial.println("[BT] done");
        }

        memset(&job, 0, sizeof(job));    // never leave a password in the queue copy
        s_typing = false;
    }
}

// -----------------------------------------------------------------------------
// setup
// -----------------------------------------------------------------------------
void ble_kbd_begin(const char* name) {
    if (name && strlen(name) > 20) {
        Serial.println("[BT] name truncated to 20 characters");
    }

    s_queue = xQueueCreate(1, sizeof(kb_job_t));
    if (!s_queue) {
        Serial.println("[BT] could not create the typing queue");
        return;
    }

    NimBLEDevice::init(name ? name : "CYD-Vault-KB");
    NimBLEDevice::setMTU(64);

    // LE Secure Connections, Just Works (no display, no keypad) **with bonding**:
    //  - without bonding the host cannot re-encrypt on reconnect, so it has to be
    //    forgotten and re-paired every time,
    //  - and an unencrypted link makes hosts refuse to subscribe to HID reports.
    // Bond keys do need NVS space, which is why setup() frees the namespaces this
    // firmware does not own before the radio starts (see radio_nvs_housekeeping()).
    NimBLEDevice::setSecurityAuth(true, false, true);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

    s_server = NimBLEDevice::createServer();
    s_server->setCallbacks(new ServerCallbacks());
    s_server->advertiseOnDisconnect(true);

    // NimBLEHIDDevice builds the whole standard layout: HID service 0x1812 (HID
    // Information, Report Map, Control Point, Protocol Mode, input/output reports
    // with their CCCDs and report references), the Device Information service and
    // an optional Battery service. Hand-rolling this is where a keyboard usually
    // loses its keystrokes - a missing CCCD or a wrong report reference makes the
    // host accept the pairing and then discard every report.
    s_hid = new NimBLEHIDDevice(s_server);
    s_hid->setManufacturer("CYD");
    s_hid->setPnp(0x02, 0x0E5E, 0x0001, 0x0001);   // sig (USB), vendor, product, version
    s_hid->setHidInfo(0x00, 0x02);                // country 0, normally connectable
    s_hid->setReportMap((uint8_t*)kHidReportMap, HID_REPORT_MAP_LEN);

    s_hid->setBatteryLevel(100);

    s_input = s_hid->getInputReport(0);
    s_boot  = s_hid->getBootInput();

    uint8_t idle[HID_INPUT_REPORT_BYTES] = { 0 };
    if (s_input) {
        s_input->setValue(idle, sizeof(idle));
        s_input->setCallbacks(new InputCallbacks());
    }
    if (s_boot) {
        s_boot->setValue(idle, sizeof(idle));
        s_boot->setCallbacks(new InputCallbacks());
    }

    // createServer() only allocates: start() is what registers the services with the
    // GATT server. Without it the host connects to a device that offers nothing, so it
    // never subscribes to the input report and every keystroke is dropped - while this
    // side happily logs "typing 4 + TAB + 8 characters" and "done".
    if (!s_server->start()) {
        Serial.println("[BT] server->start() failed - no services will be visible");
    } else {
        Serial.println("[BT] GATT services registered (HID 0x1812 + device info + battery)");
    }

    // A bond is tied to the device address: if the identity changes between boots the
    // host can never re-pair or reconnect without being forgotten first. Pin it to a
    // random *static* address derived from the chip MAC (top two bits set, as the spec
    // requires) unless the controller offers a public one.
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_BT);   // the BT controller's own MAC
    if (NimBLEDevice::setOwnAddrType(BLE_OWN_ADDR_PUBLIC)) {
        Serial.println("[BT] identity: public address");
    } else {
        uint8_t rnd[6];
        memcpy(rnd, mac, sizeof(rnd));
        rnd[0] |= 0xC0;                   // random static marker
        NimBLEDevice::setOwnAddr(rnd);
        NimBLEDevice::setOwnAddrType(BLE_OWN_ADDR_RANDOM);
        Serial.printf("[BT] identity: random static from MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
                      rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5]);
    }

    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    adv->setAppearance(0x03C1);           // HID keyboard
    adv->addServiceUUID("1812");
    adv->enableScanResponse(true);        // before setName(), so the name goes to the
    adv->setName(name ? name : "CYD-Vault-KB");   // scan response and not the 31-byte adv

    bool adv_ok = adv->start();
    Serial.printf("[BT] advertising %s (adv payload %u bytes, limit 31)\n",
                  adv_ok ? "started" : "FAILED",
                  (unsigned)adv->getAdvertisementData().getPayload().size());
    if (!adv_ok || !adv->isAdvertising()) {
        Serial.println("[BT] the device will NOT be discoverable - check the adv payload length");
    }

    xTaskCreatePinnedToCore(kb_task, "btkbd", 4096, nullptr, 2, nullptr, 0);

    Serial.printf("[BT] advertising as '%s' (HID keyboard), address %s\n",
                  name ? name : "CYD-Vault-KB",
                  NimBLEDevice::getAddress().toString().c_str());

    // BLE shares the radio and the heap with WiFi: keep an eye on what is left
    uint32_t heap = ESP.getFreeHeap();
    Serial.printf("[BT] heap after start: %u bytes, largest block %u\n",
                  (unsigned)heap, (unsigned)ESP.getMaxAllocHeap());
    if (heap < 40000) {
        Serial.println("[BT] WARNING: low heap - the web UI and the vault may get tight");
    }
}

bool ble_kbd_type_credentials(const char* user, const char* pass) {
    if (!s_queue) {
        Serial.println("[BT] keyboard not started");
        return false;
    }
    if (!s_connected) {
        Serial.println("[BT] no host connected - pair the CYD first");
        return false;
    }
    if (s_typing) {
        Serial.println("[BT] already typing");
        return false;
    }

    kb_job_t job;
    memset(&job, 0, sizeof(job));
    job.op = 0;
    strlcpy(job.user, user ? user : "", sizeof(job.user));
    strlcpy(job.pass, pass ? pass : "", sizeof(job.pass));

    if (xQueueSend(s_queue, &job, 0) != pdTRUE) {
        memset(&job, 0, sizeof(job));
        Serial.println("[BT] queue full");
        return false;
    }
    return true;
}

bool ble_kbd_type_text(const char* text) {
    if (!s_queue) {
        Serial.println("[BT] keyboard not started");
        return false;
    }
    if (!s_connected) {
        Serial.println("[BT] no host connected - pair the CYD first");
        return false;
    }
    if (s_typing) {
        Serial.println("[BT] already typing");
        return false;
    }
    if (!text || !text[0]) {
        Serial.println("[BT] that field is empty");
        return false;
    }

    kb_job_t job;
    memset(&job, 0, sizeof(job));
    job.op = 2;
    strlcpy(job.user, text, sizeof(job.user));

    if (xQueueSend(s_queue, &job, 0) != pdTRUE) {
        memset(&job, 0, sizeof(job));
        Serial.println("[BT] queue full");
        return false;
    }
    return true;
}

bool ble_kbd_tap(uint8_t keycode, uint8_t modifier) {
    if (!s_queue || !s_connected || s_typing) return false;

    kb_job_t job;
    memset(&job, 0, sizeof(job));
    job.op  = 1;
    job.key = keycode;
    job.mod = modifier;
    if (xQueueSend(s_queue, &job, 0) != pdTRUE) return false;
    return true;
}
