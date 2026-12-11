#include "ble_kbd.h"
#include "hid_map.h"
#include "hid_report_map.h"
#include "vault.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

#include <string.h>

// -----------------------------------------------------------------------------
// HID report descriptor: boot-style keyboard, 8-byte input report
//   byte 0: modifier bitmap, byte 1: reserved, bytes 2..7: up to six key codes
// -----------------------------------------------------------------------------
// descriptor lives in include/hid_report_map.h (host-tested)

static NimBLEServer*         s_server = nullptr;
static NimBLECharacteristic* s_input  = nullptr;
static volatile bool         s_connected = false;
static volatile bool         s_typing    = false;

bool ble_kbd_is_connected(void) { return s_connected; }

// -----------------------------------------------------------------------------
// GAP callbacks
// -----------------------------------------------------------------------------
class ServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* srv, NimBLEConnInfo& info) override {
        (void)srv;
        s_connected = true;
        Serial.printf("[BT] host connected: %s\n", info.getAddress().toString().c_str());
    }

    void onDisconnect(NimBLEServer* srv, NimBLEConnInfo& info, int reason) override {
        (void)srv;
        (void)info;
        s_connected = false;
        Serial.printf("[BT] host disconnected (reason %d), advertising again\n", reason);
        NimBLEDevice::getAdvertising()->start();
    }
};

// -----------------------------------------------------------------------------
// report sending (only from the typing task, so reports never interleave)
// -----------------------------------------------------------------------------
static void send_report(uint8_t modifier, uint8_t keycode) {
    uint8_t down[HID_INPUT_REPORT_BYTES] = { modifier, 0, keycode, 0, 0, 0, 0, 0 };
    uint8_t up[HID_INPUT_REPORT_BYTES]   = { 0 };

    if (s_input) {
        s_input->setValue(down, sizeof(down));
        s_input->notify();
    }
    vTaskDelay(pdMS_TO_TICKS(12));       // hosts drop reports that arrive too fast

    if (s_input) {
        s_input->setValue(up, sizeof(up));
        s_input->notify();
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
    uint8_t op;                       // 0 = credentials, 1 = single tap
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
        } else if (!job.pass[0] && !job.user[0]) {
            Serial.println("[BT] empty request, nothing typed");
        } else {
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

    // bonding + LE Secure Connections, Just Works (no display, no keypad)
    NimBLEDevice::setSecurityAuth(true, false, true);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

    s_server = NimBLEDevice::createServer();
    s_server->setCallbacks(new ServerCallbacks());
    s_server->advertiseOnDisconnect(true);

    NimBLEService* hid = s_server->createService("1812");

    NimBLECharacteristic* info = hid->createCharacteristic("2a4a", NIMBLE_PROPERTY::READ);
    uint8_t hidInfo[4] = { 0x11, 0x01, 0x00, 0x03 };   // bcdHID 1.11, country 0, flags
    info->setValue(hidInfo, sizeof(hidInfo));

    NimBLECharacteristic* map = hid->createCharacteristic("2a4b", NIMBLE_PROPERTY::READ);
    map->setValue(kHidReportMap, HID_REPORT_MAP_LEN);

    hid->createCharacteristic("2a4c", NIMBLE_PROPERTY::WRITE_NR);   // HID control point

    NimBLECharacteristic* proto = hid->createCharacteristic(
        "2a4e", (uint16_t)(NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE_NR));
    uint8_t reportProtocol = 1;
    proto->setValue(&reportProtocol, 1);

    s_input = hid->createCharacteristic(
        "2a4d", (uint16_t)(NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY));

    // Report Reference descriptor: report id 0, type 1 (input)
    NimBLEDescriptor* ref = s_input->createDescriptor(
        "2908", NIMBLE_PROPERTY::READ, 2);
    uint8_t refVal[2] = { 0x00, 0x01 };
    ref->setValue(refVal, sizeof(refVal));

    uint8_t idle[HID_INPUT_REPORT_BYTES] = { 0 };
    s_input->setValue(idle, sizeof(idle));

    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    adv->setAppearance(0x03C1);           // HID keyboard
    adv->addServiceUUID("1812");
    adv->setName(name ? name : "CYD-Vault-KB");
    adv->enableScanResponse(true);
    adv->start();

    xTaskCreatePinnedToCore(kb_task, "btkbd", 4096, nullptr, 2, nullptr, 0);

    Serial.printf("[BT] advertising as '%s' (HID keyboard)\n", name ? name : "CYD-Vault-KB");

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
