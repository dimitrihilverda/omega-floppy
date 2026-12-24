// After the Bluetooth part of AmiHID (the same author's mouse adapter for the real Amiga), on NimBLE-Arduino 1.4.
#include "ble_mouse.h"
#include <NimBLEDevice.h>
#include <atomic>
#include "hid_report.h"

namespace BleMouse {
volatile uint32_t reports = 0;
volatile uint32_t seen = 0, tries = 0; volatile int lastCode = 0;
volatile int lastError = 0;          // step at which the last connection failed

static Moved moved = nullptr;
static NimBLEClient *client = nullptr;
static hid_map_t map_;
static TaskHandle_t task = nullptr;
static SemaphoreHandle_t nameLock;
static String nameNow, nameFound;
static NimBLEAddress target;
static std::atomic<bool> found{false}, connected{false}, wantPair{false}, wantForget{false};
static std::atomic<uint32_t> pairUntil{0};
static const NimBLEUUID HID((uint16_t)0x1812), REPORT_MAP((uint16_t)0x2A4B), REPORT((uint16_t)0x2A4D), PROTOCOL((uint16_t)0x2A4E), REPORT_REF((uint16_t)0x2908);

// Only a mouse we know; in the minute of pairing only a new one.
struct Found : NimBLEAdvertisedDeviceCallbacks {
  void onResult(NimBLEAdvertisedDevice *d) override {
    if (found || connected) return;
    const bool known = NimBLEDevice::isBonded(d->getAddress());
    if (pairUntil ? known || !(d->isAdvertisingService(HID) || (d->haveAppearance() && d->getAppearance() == 0x03C2)) : !known) return;
    target = d->getAddress();
    xSemaphoreTake(nameLock, portMAX_DELAY); nameFound = d->getName().c_str(); xSemaphoreGive(nameLock);
    found = true; seen++;
    NimBLEDevice::getScan()->stop();
    xTaskNotifyGive(task);
  }
};
struct Link : NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient *) override { connected = false; moved(0, 0, 0, 0); xTaskNotifyGive(task); }
  bool onConnParamsUpdateRequest(NimBLEClient *, const ble_gap_upd_params *) override { return true; }
};
static Found onFound; static Link onLink;

static void report(uint8_t id, const uint8_t *d, size_t n) {
  if (hid_report_kind(&map_, id) != HID_KIND_MOUSE) return;
  const hid_field_t *x = hid_find(&map_, id, 1, 0x30), *y = hid_find(&map_, id, 1, 0x31);
  if (!x && !y) return;
  uint8_t b = 0;
  for (int i = 0; i < 5; i++) if (hid_field_value(hid_find(&map_, id, 9, i + 1), d, n)) b |= 1 << i;
  reports++;
  moved(hid_field_value(x, d, n), hid_field_value(y, d, n), hid_field_value(hid_find(&map_, id, 1, 0x38), d, n), b);
}

static bool fail(int step) { lastError = step; lastCode = client->getLastError(); if (client->isConnected()) client->disconnect(); return false; }
static bool connect() {
  if (!client) {
    client = NimBLEDevice::createClient();
    client->setClientCallbacks(&onLink, false);
    client->setConnectTimeout(6);
  }
  tries++;
  client->setConnectionParams(9, 12, 0, 300);          // 11 to 15 ms: smooth, and room for the Wi-Fi in between
  if (!client->connect(target)) return fail(1);
  if (!client->secureConnection()) return fail(2);
  NimBLERemoteService *hid = client->getService(HID);
  if (!hid) return fail(3);
  NimBLERemoteCharacteristic *rm = hid->getCharacteristic(REPORT_MAP);
  if (!rm) return fail(4);
  const NimBLEAttValue desc = rm->readValue();
  hid_parse(desc.data(), desc.length(), &map_);
  if (hid_map_kind(&map_) != HID_KIND_MOUSE) {
    // Forget it only when it is new and has told what it is: a connection that falters here reads nothing, and that
    // cost a mouse its pairing.
    if (pairUntil && desc.length() && client->isConnected()) NimBLEDevice::deleteBond(target);
    return fail(5);
  }
  if (NimBLERemoteCharacteristic *pm = hid->getCharacteristic(PROTOCOL)) { const uint8_t whole = 1; pm->writeValue(&whole, 1, false); }
  int n = 0;
  for (NimBLERemoteCharacteristic *c : *hid->getCharacteristics(true)) {
    if (c->getUUID() != REPORT || !c->canNotify()) continue;
    uint8_t id = 0, type = 1;
    if (NimBLERemoteDescriptor *r = c->getDescriptor(REPORT_REF)) { const NimBLEAttValue v = r->readValue(); if (v.length() >= 2) { id = v.data()[0]; type = v.data()[1]; } }
    if (type == 1 && c->subscribe(true, [id](NimBLERemoteCharacteristic *, uint8_t *d, size_t len, bool) { report(id, d, len); }, true)) n++;
  }
  if (!n) return fail(6);
  xSemaphoreTake(nameLock, portMAX_DELAY); nameNow = nameFound; xSemaphoreGive(nameLock);
  lastError = 0;
  return client->isConnected();
}

static void run(void *) {
  NimBLEScan *scan = NimBLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(&onFound, true);
  scan->setMaxResults(0);                              // only the callback: no list that grows
  scan->setActiveScan(true);                           // for the name
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
    if (wantForget.exchange(false)) {
      pairUntil = 0; found = false; scan->stop();
      if (client && client->isConnected()) { client->disconnect(); delay(300); }
      NimBLEDevice::deleteAllBonds();
    }
    if (wantPair.exchange(false)) {
      found = false; scan->stop();
      if (client && client->isConnected()) { client->disconnect(); delay(300); }
      pairUntil = (millis() + 60000) | 1;
    }
    if (pairUntil && (int32_t)(millis() - pairUntil) >= 0) { pairUntil = 0; scan->stop(); }
    if (found) {
      if (connect()) { connected = true; pairUntil = 0; }
      else delay(150);                                  // it is awake now, but not for long
      found = false;
    }
    if (connected && !client->isConnected()) connected = false;
    if (!connected && !scan->isScanning() && (pairUntil || NimBLEDevice::getNumBonds())) {
      // The radio is shared with the Wi-Fi: while pairing half of the time, otherwise a quarter.
      scan->setInterval(100); scan->setWindow(pairUntil ? 50 : 25);
      scan->start(0, nullptr, false);
    }
  }
}

void begin(const char *name, Moved m) {
  moved = m; nameLock = xSemaphoreCreateMutex();
  NimBLEDevice::init(name);
  NimBLEDevice::setSecurityAuth(true, false, true);    // remembered, no code to type
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
  xTaskCreatePinnedToCore(run, "blemouse", 7168, nullptr, 2, &task, 0);
}
void pair() { wantPair = true; if (task) xTaskNotifyGive(task); }
void forget() { wantForget = true; if (task) xTaskNotifyGive(task); }
const char *state() { return !task ? "off" : connected ? "connected" : pairUntil ? "pairing" : NimBLEDevice::getNumBonds() ? "searching" : "none"; }
String name() { if (!task || !connected) return ""; xSemaphoreTake(nameLock, portMAX_DELAY); String n = nameNow; xSemaphoreGive(nameLock); return n; }
}
