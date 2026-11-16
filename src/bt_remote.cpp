#include "bt_remote.h"
#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>

// Custom media-remote GATT profile
#define BT_SERVICE_UUID   "a0e10000-1234-5678-9abc-def012345678"
#define BT_CMD_UUID       "a0e10001-1234-5678-9abc-def012345678"
#define BT_STATUS_UUID    "a0e10002-1234-5678-9abc-def012345678"

static bool s_enabled = false;
static bool s_connected = false;
static char s_name[32] = "ESP32-Media";
static char s_status[32] = "Off";
static char s_now[64] = "";

static BLEServer* s_server = NULL;
static BLECharacteristic* s_status_char = NULL;
static BLEAdvertising* s_advertising = NULL;
static bt_command_cb_t s_cmd_cb = NULL;

// -----------------------------------------------------------------------------
// Callbacks
// -----------------------------------------------------------------------------
class ServerCallbacks : public BLEServerCallbacks {
    void onConnect(BLEServer* srv) override {
        (void)srv;
        s_connected = true;
        strncpy(s_status, "Connected", sizeof(s_status) - 1);
        Serial.println("[BLE] Peer connected");
    }

    void onDisconnect(BLEServer* srv) override {
        (void)srv;
        s_connected = false;
        strncpy(s_status, "Advertising", sizeof(s_status) - 1);
        Serial.println("[BLE] Peer disconnected - restarting advertising");
        // Make the device discoverable again
        if (s_enabled && s_advertising) {
            s_advertising->start();
        }
    }
};

class CommandCallbacks : public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic* ch) override {
        // Arduino-ESP32 3.x returns String here (not std::string)
        String v = ch->getValue();
        if (v.length() == 0) return;
        uint8_t cmd = (uint8_t)v[0];
        Serial.printf("[BLE] cmd 0x%02X\n", cmd);
        if (s_cmd_cb) s_cmd_cb(cmd);
    }
};

// -----------------------------------------------------------------------------
// Public API
// -----------------------------------------------------------------------------
bool bt_remote_enable(const char* device_name) {
    if (s_enabled) return true;

    if (device_name && device_name[0]) {
        strncpy(s_name, device_name, sizeof(s_name) - 1);
        s_name[sizeof(s_name) - 1] = '\0';
    }

    Serial.printf("[BLE] Enabling as \"%s\" ...\n", s_name);

    BLEDevice::init(s_name);
    BLEDevice::setPower(ESP_PWR_LVL_P9);

    s_server = BLEDevice::createServer();
    if (!s_server) {
        Serial.println("[BLE] createServer failed");
        return false;
    }
    s_server->setCallbacks(new ServerCallbacks());

    BLEService* svc = s_server->createService(BT_SERVICE_UUID);

    BLECharacteristic* cmd = svc->createCharacteristic(
        BT_CMD_UUID,
        BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
    cmd->setCallbacks(new CommandCallbacks());

    s_status_char = svc->createCharacteristic(
        BT_STATUS_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
    s_status_char->addDescriptor(new BLE2902());
    s_status_char->setValue(s_now);

    svc->start();

    s_advertising = BLEDevice::getAdvertising();
    s_advertising->addServiceUUID(BT_SERVICE_UUID);
    s_advertising->setScanResponse(true);
    s_advertising->setMinPreferred(0x06);
    BLEDevice::startAdvertising();

    s_enabled = true;
    s_connected = false;
    strncpy(s_status, "Advertising", sizeof(s_status) - 1);

    Serial.println("[BLE] Advertising started - pair from your phone");
    return true;
}

void bt_remote_disable(void) {
    if (!s_enabled) return;

    Serial.println("[BLE] Disabling...");
    if (s_advertising) {
        s_advertising->stop();
        s_advertising = NULL;
    }
    if (s_server && s_connected) {
        s_server->disconnect(s_server->getConnId());
    }

    BLEDevice::deinit(true);   // free the BT controller/heap

    s_server = NULL;
    s_status_char = NULL;
    s_enabled = false;
    s_connected = false;
    strncpy(s_status, "Off", sizeof(s_status) - 1);
}

bool bt_remote_is_enabled(void) {
    return s_enabled;
}

bool bt_remote_is_connected(void) {
    return s_connected;
}

const char* bt_remote_status_text(void) {
    return s_status;
}

const char* bt_remote_name(void) {
    return s_name;
}

void bt_remote_set_command_cb(bt_command_cb_t cb) {
    s_cmd_cb = cb;
}

void bt_remote_publish_now_playing(const char* text) {
    if (!text) return;
    strncpy(s_now, text, sizeof(s_now) - 1);
    s_now[sizeof(s_now) - 1] = '\0';

    if (s_enabled && s_status_char) {
        s_status_char->setValue(s_now);
        if (s_connected) s_status_char->notify();
    }
}
