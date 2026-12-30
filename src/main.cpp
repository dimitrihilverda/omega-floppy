// OMEGA-Floppy: an ESP32-S3 SuperMini as a Greaseweazle V4.1 with one Amiga
// drive, or two (/api/df1). TheA1200 (amiberry) sees them as DF0 and DF1. A disk comes from a WebDAV
// server or an upload, picked in the web app (web/app.html), the one all OMEGA drives share.
//   USB stack's task  the Amiga's commands and the flux, in TinyUSB's callbacks:
//                     TinyUSB's endpoints are not safe to use from another task
//   net               Wi-Fi and the web page, on the other core than USB (which would
//                     starve it while the Amiga reads); changes disks under `driveLock`
//   nas               everything that waits for the NAS, one job at a time, and its
//                     answers to the browser: the page stays alive during a download
// Without home Wi-Fi: network "OMEGA-Floppy", password gotek1234, 192.168.4.1.
#include <Arduino.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include "esp_wifi.h"
#include "esp_rom_crc.h"
#include <algorithm>
#include "USB.h"
#include "tusb.h"
#include "esp32-hal-tinyusb.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/usb_struct.h"
#include "nas.h"
#include "list_cache.h"
#include <soc/usb_serial_jtag_reg.h>
#include "gw_drive.h"
#include "second_port.h"
#include "net_disk.h"
#include "save_file.h"
#include "test_disk.h"
#include "ble_mouse.h"
#include "fleet.h"

#define FW_VERSION "0.22"
static const char *NAME = "OMEGA-Floppy", *HOST = "omega-floppy", *AP_PASS = "gotek1234";

#define FILE_IN_FLASH(sym, id) \
  extern const uint8_t id[] asm("_binary_" sym "_start"); extern const uint8_t id##End[] asm("_binary_" sym "_end");
FILE_IN_FLASH("web_app_html_gz", appPage)
FILE_IN_FLASH("web_wifi_html_gz", wifiPage)
FILE_IN_FLASH("web_inter_latin_woff2", font)
FILE_IN_FLASH("disk_boot_bin", bootBin)

// WebServer serves one connection at a time and waits up to 5 s for a silent one (browsers open
// spare connections). Here they wait aside, and whoever has asked something is served.
class PageServer : public WebServer {
  static constexpr int N = 8;
  WiFiClient idle[N]; uint32_t since[N] = {}; bool used[N] = {};
public:
  PageServer() : WebServer(80) {}
  void serve() {
    if (WiFiClient c = _server.available()) {
      int k = 0;
      for (int i = 0; i < N; i++) { if (!used[i]) { k = i; break; } if ((int32_t)(since[i] - since[k]) < 0) k = i; }
      idle[k] = c; since[k] = millis(); used[k] = true;       // full: the oldest silent one goes
    }
    for (int i = 0; i < N; i++) {
      if (!used[i]) continue;
      const bool asks = idle[i].available() > 0;
      if (!asks && idle[i].connected() && millis() - since[i] < 20000) continue;
      WiFiClient c = idle[i];
      idle[i] = WiFiClient(); used[i] = false;
      if (!asks) continue;
      _currentClient = c; _currentStatus = HC_WAIT_READ; _statusChange = millis();
      c = WiFiClient();
      handleClient();
      return;
    }
  }
};
static PageServer web;
static DNSServer dns;
static Preferences prefs;
// Of the two extras on the plug one can be on: DF1 or the NAS disk.
extern "C" usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *count) { *count = SecondPort::tell.sent || NetDisk::on; return NetDisk::on ? &NetDisk::ours : &SecondPort::ours; }
static GwDrive drive, *drives[2] = {&drive, nullptr};
static bool two = false;            // DF1 is on (set at the start): a second Greaseweazle on the same plug
static SemaphoreHandle_t driveLock;

// ---- the disk ---------------------------------------------------------------------
// With one drive the memory for the other disk is there to fill while the Amiga goes on with this one. With two each
// drive has its own, and the old disk goes out when the new one starts to come in.
static uint8_t *disk[2];            // PSRAM
static int inDrive = 0;             // the one DF0 has, when it is the only drive
static int bufferOf(int d) { return two ? d : inDrive; }
static int spareFor(int d) { return two ? d : 1 - inDrive; }
static uint8_t *arena;              // PSRAM: a NAS folder's list, or a picture on its way
static const size_t ARENA = 160 * 1024;
static volatile bool stopUsb = false, wantFlash = false;
struct Slot { bool loaded = false; uint32_t loadId = 0; String name, nas; };
static Slot slot[2];                // what is in DF0 and DF1
static uint32_t lastId = 0;
// What the Amiga writes goes to the NAS as a file of its own, <disk>.adf.save, next to the disk it came from
// (save_file.h); from then on that is laid over the original when it is loaded. The original is never written. Until
// that file is there, the memory of the disk is not used for another one.
struct Image {
  String path; NasServer server;    // where it came from; no path: it cannot be saved
  bool original = false, fromSave = false;
  volatile uint32_t writes = 0, saved = 0, at = 0;
  uint32_t crc = 0;                 // of the original
  uint8_t map[SaveFile::MAP];       // the sectors that differ from it
  bool pending() const { return writes != saved; }
};
static Image image[2];              // of disk[0] and disk[1]
static bool protect[2] = {true, true};   // /api/disk/wp
static const char *const LAST[2] = {"last", "last1"}, *const WP[2] = {"wp", "wp1"};   // names of the settings
static volatile uint32_t saves = 0, saveRetry = 0, restartAt = 0;
static char saveError[96] = "";     // written by nasTask
static bool pending() { return image[0].pending() || image[1].pending(); }
static bool canWrite(int k) { return !protect[two ? k : 0] && image[k].path.length() && !image[k].original; }

struct Locked { Locked() { xSemaphoreTake(driveLock, portMAX_DELAY); } ~Locked() { xSemaphoreGive(driveLock); } };

// ---- USB: all of this runs in TinyUSB's own task ------------------------------------
static uint16_t cdcDescriptor(uint8_t *dst, uint8_t *itf) {
  const uint8_t name = tinyusb_add_string_descriptor("Greaseweazle");
  const uint8_t d[TUD_CDC_DESC_LEN] = {TUD_CDC_DESCRIPTOR(*itf, name, 0x85, 64, 0x03, 0x84, 64)};
  *itf += 2;
  memcpy(dst, d, sizeof d);
  return sizeof d;
}
// The chip has 256 words of memory for all USB packets. TinyUSB's driver files the size of a sending endpoint's part
// under the number of the endpoint, but the chip looks under the number of the part: ours was left at its default,
// the whole memory, on top of all the others. So the parts are laid out here, after the ones of endpoint 0.
extern "C" bool __real_dcd_edpt_open(uint8_t, tusb_desc_endpoint_t const *);
extern "C" bool __wrap_dcd_edpt_open(uint8_t port, tusb_desc_endpoint_t const *d) {
  uint32_t parts[4]; for (int i = 0; i < 4; i++) parts[i] = USB0.dieptxf[i];
  const bool ok = __real_dcd_edpt_open(port, d);
  for (int i = 0; i < 4; i++) USB0.dieptxf[i] = parts[i];      // it may have hit the part of another endpoint
  if (!ok) return false;
  const uint8_t ep = d->bEndpointAddress & 15;
  if (!(d->bEndpointAddress & 0x80) || !ep) return true;
  const uint32_t part = USB0.in_ep_reg[ep].diepctl >> 22 & 15;
  if (!part || part > 4) return true;
  static uint32_t next = 0;
  if (part == 1) next = (USB0.gnptxfsiz & 0xffff) + (USB0.gnptxfsiz >> 16);
  const uint32_t want = d->bmAttributes.xfer != TUSB_XFER_BULK ? 16 : two || NetDisk::on ? 64 : 128, size = next + want <= 240 ? want : 16;
  USB0.dieptxf[part - 1] = size << 16 | next;
  next += size;
  return true;
}
// TinyUSB's ESP32-S3 driver reports a sent packet from its interrupt and then
// still touches that endpoint. When its task runs on the other core it has the
// next packet under way by then: packets vanish, or the endpoint stops for good.
// So the task is pinned to the core of the interrupt (setup's, 1). The core
// creates it unpinned, hence this linker wrap (platformio.ini).
extern "C" BaseType_t __real_xTaskCreatePinnedToCore(TaskFunction_t, const char *, const uint32_t, void *const, UBaseType_t, TaskHandle_t *const, const BaseType_t);
extern "C" BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t f, const char *const name, const uint32_t stack, void *const arg,
                                                     UBaseType_t prio, TaskHandle_t *const h, const BaseType_t core) {
  return __real_xTaskCreatePinnedToCore(f, name, stack, arg, prio, h, name && !strcmp(name, "usbd") ? 1 : core);
}
// A real drive gives 207 KB/s of flux. Much more only makes TheA1200 decode more at
// once (the sound stutters), so the stream is paced; 0 = as fast as USB goes.
static volatile uint32_t pace = 260;                    // KB/s, /api/pace
struct Port { const uint8_t n; explicit Port(uint8_t i) : n(i) {} uint32_t from = 0, sent = 0, changes = 0; volatile bool paused = false; bool dtr = false; };
static Port port[2] = {Port(0), Port(1)};
static uint32_t portRoom(const Port &p) { return p.n ? SecondPort::room() : tud_cdc_n_write_available(0); }
static void portWrite(const Port &p, const uint8_t *b, uint32_t n) { if (p.n) SecondPort::write(b, n); else tud_cdc_n_write(0, b, n); }
static void portFlush(const Port &p) { if (p.n) SecondPort::flush(); else tud_cdc_n_write_flush(0); }
static void pump(Port &p) {         // fill the USB buffer; a sent packet or paceTimer calls again
  uint8_t b[64];
  if (stopUsb) return;
  GwDrive &g = *drives[p.n];
  for (;;) {
    const uint32_t room = portRoom(p);
    if (!room) break;
    const uint32_t kb = pace;
    const bool limited = kb && g.reading();
    if (!limited) { p.from = micros(); p.sent = 0; }
    else if (p.sent > 2048 + (uint64_t)(micros() - p.from) * kb * 1024 / 1000000) { p.paused = true; break; }
    const size_t n = g.transmit(b, room < sizeof b ? room : sizeof b);
    if (!n) break;
    p.sent += n;
    portWrite(p, b, n);
  }
  portFlush(p);
}
extern "C" void usbd_defer_func(void (*func)(void *), void *param, bool in_isr);    // runs it in TinyUSB's task
static void paceTick(void *) {
  if (port[0].paused || port[1].paused)
    usbd_defer_func([](void *) { Locked l; for (Port &p : port) if (p.paused) { p.paused = false; pump(p); } }, nullptr, false);
}
static void received(Port &p, const uint8_t *b, uint32_t n) {       // the lock is ours
  GwDrive &g = *drives[p.n];
  for (uint32_t i = 0; i < n; i++) g.receive(b[i], millis());
  if (g.changes != p.changes) { p.changes = g.changes; Image &m = image[bufferOf(p.n)]; m.at = millis(); m.writes = m.writes + 1; }
}
void tud_cdc_rx_cb(uint8_t) {
  uint8_t b[64];
  Locked l;
  while (const uint32_t n = tud_cdc_n_read(0, b, sizeof b)) received(port[0], b, n);
  pump(port[0]);
}
void tud_cdc_tx_complete_cb(uint8_t) { Locked l; pump(port[0]); }
static void freshStart(Port &p) { Locked l; drives[p.n]->resetComms(); if (p.n) SecondPort::clear(); else tud_cdc_n_write_clear(0); }
static bool mouseIn = false;         // the Bluetooth mouse is on (set at the start)
static volatile int8_t wantReport = -1;  // on this port
static volatile uint32_t mouseSent = 0, mouseMissed = 0;
static void lineState(Port &p, bool dtr) {
  if (dtr && !p.dtr) freshStart(p);  // the port was opened
  p.dtr = dtr;
}
static void lineSpeed(Port &p, uint32_t bits) {
  if (bits == 1200) wantFlash = true;    // a PC can flash without the BOOT button
  if (bits == 4800) wantReport = p.n;    // the state as JSON, for when the Wi-Fi is the problem
  if (bits == 10000) freshStart(p);      // how Greaseweazle host tools ask for a clean start
}
void tud_cdc_line_state_cb(uint8_t, bool dtr, bool) { lineState(port[0], dtr); }
void tud_cdc_line_coding_cb(uint8_t, cdc_line_coding_t const *c) { lineSpeed(port[0], c->bit_rate); }
static void startSecondPort() {
  SecondPort::begin({[](const uint8_t *b, uint32_t n) { Locked l; received(port[1], b, n); pump(port[1]); },
                     [] { Locked l; pump(port[1]); },
                     [](bool dtr) { lineState(port[1], dtr); },
                     [](uint32_t bits) { lineSpeed(port[1], bits); }});
}
// Into the ROM's bootloader: leave the bus, hand the USB pins back, reset.
static void toBootloader() {
  stopUsb = true;
  delay(50);
  tud_disconnect();
  delay(100);
  SET_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
  CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG, RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL | RTC_CNTL_USB_PAD_ENABLE);
  REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
  SET_PERI_REG_MASK(RTC_CNTL_OPTIONS0_REG, RTC_CNTL_SW_SYS_RST);
  for (;;) {}
}

// The memory for the next disk in this drive. False: it still holds changes that are not on the NAS.
static bool unsaved(int d) { return image[spareFor(d)].pending(); }
static void putAway(int d) { Slot &s = slot[d]; s.loaded = false; s.loadId = ++lastId; s.name = s.nas = ""; }
static bool claim(int d) {
  if (!two) return !unsaved(d);
  { Locked l; if (unsaved(d)) return false; drives[d]->eject(); image[d].path = ""; }
  if (slot[d].loaded) putAway(d);
  return true;
}
// That memory holds a whole disk: into the drive with it.
static void insertDisk(int d, const String &name, const String &nas, const NasServer *server = nullptr, bool original = false, bool fromSave = false) {
  const int k = spareFor(d);
  Image &m = image[k];              // of a NAS disk doLoad filled in crc and map
  m.path = server ? nas : String(); if (server) m.server = *server;
  m.original = original; m.fromSave = fromSave; m.writes = m.saved = 0;
  { Locked l; drives[d]->insert(disk[k], canWrite(k), m.map); if (!two) inDrive = k; }   // from here the old one is free, once it is saved
  Slot &s = slot[d]; s.loaded = true; s.loadId = ++lastId; s.name = name; s.nas = nas;
  prefs.putString(LAST[d], nas);
}
static void ejectDisk(int d) {
  { Locked l; drives[d]->eject(); }
  putAway(d);
  prefs.putString(LAST[d], "");
}

// ---- settings ---------------------------------------------------------------------
static String ssid, wifiPass, nasHost, nasUser, nasPass, nasDir, skin, favs;
static int8_t txPower;              // quarter dBm, /api/txpower: these boards may do better below full power
static bool nasOn, nasHttps, dutch;
static uint16_t nasPort;
static bool diskOn; static String diskDir;     // a folder of the NAS as a USB disk (net_disk.h)
static void readSettings() {
  prefs.begin("floppy");
  auto s = [](const char *k, const char *d = "") { return prefs.isKey(k) ? prefs.getString(k, d) : String(d); };
  ssid = s("ssid"); wifiPass = s("wpass");
  nasHost = s("dhost"); nasUser = s("duser"); nasPass = s("dpass"); nasDir = s("dpath", "/");
  nasOn = prefs.getBool("don", false); nasHttps = prefs.getBool("dhttps", false); nasPort = prefs.getUShort("dport", 80);
  pace = prefs.getUShort("pace", 260);
  // Some boards (ESP32-S3-Zero and its copies) can be seen but not joined at full power. So a new board starts with
  // 8.5 dBm and keeps it; one that already has a home network stays as it was.
  txPower = prefs.getChar("txp", ssid.length() ? 78 : 34);
  for (int d : {0, 1}) protect[d] = prefs.getBool(WP[d], true);
  two = prefs.getBool("df1", false);
  diskOn = !two && prefs.getBool("ndisk", false); diskDir = s("ndpath", "/");
  dutch = prefs.getBool("nl", false); skin = s("skin"); favs = s("favs");
}

// ---- replies ------------------------------------------------------------------------
static String quoted(const char *s) {
  String o = "\"";
  for (; *s; s++) {
    const uint8_t c = *s;
    if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
    else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += (char)c;
  }
  return o += '"';
}
static String quoted(const String &s) { return quoted(s.c_str()); }
static const char *yes(bool b) { return b ? "true" : "false"; }
static void json(const String &s, int code = 200) { web.sendHeader("Cache-Control", "no-store"); web.send(code, "application/json", s); }
static void refuse(int code, const char *err, const char *id = "error") {
  json("{\"error\":" + quoted(err) + ",\"code\":\"" + id + "\"}", code);
}
// The page goes out on a task of their own: a phone that walks away holds up nobody.
struct Blob { WiFiClient client; const uint8_t *p; size_t n; };
static QueueHandle_t blobs;
static void sendAll(WiFiClient &c, const uint8_t *p, size_t n) {
  while (n) { const size_t k = c.write(p, n > 4096 ? 4096 : n); if (!k) break; p += k; n -= k; }
}
static void blobTask(void *) {
  for (Blob *b;;) if (xQueueReceive(blobs, &b, portMAX_DELAY)) { sendAll(b->client, b->p, b->n); b->client.stop(); delete b; }
}
static void blob(const char *type, const uint8_t *p, size_t n) {    // p stays: flash
  web.setContentLength(n);
  web.send(200, type, "");
  Blob *b = new Blob{web.client(), p, n};
  if (!xQueueSend(blobs, &b, 0)) delete b;
}
// The browser keeps the page and only asks whether it is still the same one.
static void page(const uint8_t *p, const uint8_t *end) {
  const String tag = "\"" + String(esp_rom_crc32_le(0, p, end - p), HEX) + "\"";
  web.sendHeader("Cache-Control", "no-cache");
  web.sendHeader("ETag", tag);
  if (web.header("If-None-Match") == tag) return web.send(304, "text/html", "");
  web.sendHeader("Content-Encoding", "gzip");
  blob("text/html; charset=utf-8", p, end - p);
}
static bool apOn = false;                   // our own network
static volatile uint8_t wifiError = 0;      // why joining fails: 1 = password, 2 = network not found
static volatile uint32_t dropAt = 0;
static volatile uint8_t lastReason = 0; static volatile uint16_t drops = 0;
static bool joined() { return WiFi.status() == WL_CONNECTED; }
static String address() { return joined() ? WiFi.localIP().toString() : WiFi.softAPIP().toString(); }

static uint32_t slowest[5];         // ms, the longest each part of netTask has held up the page: Wi-Fi, page, scan, disk, pause
static int loads;                   // NAS disks asked for and not in the drive yet: they own the free buffer
// The state of the radio: which access point (the end of its address), and why the last try ended.
static String wifiState() {
  wifi_ap_record_t a; const bool on = esp_wifi_sta_get_ap_info(&a) == ESP_OK;
  char b[8] = ""; if (on) snprintf(b, sizeof b, "%02x:%02x", a.bssid[4], a.bssid[5]);
  return String("{\"state\":") + WiFi.status() + ",\"ap\":\"" + b + "\",\"channel\":" + (on ? a.primary : 0) + ",\"signal\":" + (on ? a.rssi : 0) +
    ",\"reason\":" + lastReason + ",\"drops\":" + drops + ",\"setup\":" + yes(apOn) + "}";
}
static bool writable(int d) { return slot[d].loaded && canWrite(bufferOf(d)); }
static bool locked(int d) { return slot[d].loaded ? !writable(d) : protect[d]; }
static String storedJson(int d) {   // only of a disk the Amiga has written to
  const Image &m = image[bufferOf(d)];
  return slot[d].loaded && m.writes ? String(",\"stored\":") + yes(!m.pending()) : String();
}
static String driveJson(const GwDrive &g) {
  return String("{\"cmds\":") + g.stats.cmds + ",\"reads\":" + g.stats.reads + ",\"bad\":" + g.stats.badCmds + ",\"writes\":" + g.stats.writes +
    ",\"sectors\":" + g.stats.sectors + ",\"refused\":" + g.stats.badSectors + ",\"odd\":" + g.stats.odd + ",\"resyncs\":" + g.stats.resyncs + ",\"last\":" + g.lastCmd + "}";
}
static String diskJson();
static String statusJson() {
  const Slot &a = slot[0], &b = slot[1];
  const Image &m = image[bufferOf(0)];
  return String("{\"fw\":\"" FW_VERSION "\",\"loaded\":") + yes(a.loaded) + ",\"name\":" + quoted(a.name) +
    ",\"size\":901120,\"max\":901120,\"load_id\":" + a.loadId + ",\"wp\":" + yes(locked(0)) + storedJson(0) +
    ",\"save\":{\"able\":" + yes(a.loaded && m.path.length() && !m.original) + ",\"used\":" + yes(a.loaded && m.fromSave) + ",\"pending\":" + (image[0].pending() + (!two && image[1].pending())) +
    ",\"done\":" + saves + ",\"error\":" + quoted(saveError) + "},\"df1\":{\"on\":" + yes(two) +
    (two ? String(",\"mounted\":") + yes(b.loaded) + ",\"name\":" + quoted(b.name) + ",\"load_id\":" + b.loadId + ",\"wp\":" + yes(locked(1)) + storedJson(1) +
      ",\"pending\":" + yes(image[1].pending()) + ",\"gw\":" + driveJson(*drives[1]) : String()) + "},\"amiga\":" + yes(tud_mounted()) +
    ",\"mode\":\"wifi\",\"devname\":\"" + HOST + "\",\"ssid\":" + quoted(ssid) + ",\"ip\":\"" + address() +
    "\",\"rssi\":" + (joined() ? WiFi.RSSI() : 0) + ",\"wifi_error\":\"" + (joined() || !wifiError ? "" : wifiError == 1 ? "password" : "not_found") + "\",\"mouse\":{\"state\":\"" + BleMouse::state() + "\",\"name\":" + quoted(BleMouse::name()) + ",\"moves\":" + BleMouse::reports + ",\"sent\":" + mouseSent + ",\"missed\":" + mouseMissed + ",\"error\":" + BleMouse::lastError + ",\"code\":" + BleMouse::lastCode + ",\"seen\":" + BleMouse::seen + ",\"tries\":" + BleMouse::tries + "},\"fleet\":{\"heard\":" + Fleet::heard + ",\"pushes\":" + Fleet::pushes + "},\"wifi\":" + wifiState() + ",\"heap\":" + ESP.getFreeHeap() + ",\"heap_low\":" + ESP.getMinFreeHeap() + ",\"psram\":" + ESP.getFreePsram() +
    ",\"netdisk\":" + diskJson() + ",\"pace\":" + pace + ",\"txpower\":" + txPower + ",\"held\":[" + slowest[0] + "," + slowest[1] + "," + slowest[2] + "," + slowest[3] + "," + slowest[4] + "],\"reset\":" + (int)esp_reset_reason() + ",\"uptime\":" + millis() / 1000 + ",\"loading\":" + loads +
    ",\"gw\":" + driveJson(drive) + "}";
}
static void infoJson() {
  json(String("{\"device\":\"") + NAME + "\",\"firmware\":\"" FW_VERSION "\",\"lang\":\"" + (dutch ? "nl" : "en") +
    "\",\"drive_names\":[\"DF0\"" + (two ? ",\"DF1\"" : "") + "],\"heap_free\":" + ESP.getFreeHeap() + ",\"psram_free\":" + ESP.getFreePsram() +
    ",\"features\":[\"drives\",\"webdav\",\"skins\",\"testdisk\",\"ota\",\"wifi\",\"lang\",\"mouse\",\"wp\",\"save\",\"netdisk\"" + (two ? ",\"df1\"" : "") + "]}");
}

// ---- a disk from the browser ----------------------------------------------------------
static bool refuseUnsaved() {        // the memory for a next disk still holds changes that are not on the NAS
  refuse(409, "what the Amiga wrote to the disk before is not on the NAS yet, try again in a moment", "unsaved");
  return true;
}
static bool whichDrive(int &d) {    // drive=1: DF1
  d = web.arg("drive") == "1";
  if (!d || two) return true;
  refuse(409, "DF1 is off", "df1_off");
  return false;
}
static bool panelHas = false;       // the touchscreen is filling it (fleet.h)
static volatile bool listHas = false;     // the list of the NAS disk is being made in it (doDisk)
static bool refuseBusy() {
  if (listHas) refuse(409, dutch ? "De mappen van de NAS worden gelezen, probeer het over een minuut weer" : "The folders of the NAS are being read, try again in a minute", "busy");
  else refuse(409, "another disk is on its way", "busy");
  return true;
}
static size_t upLen; static int upDrive; static String upName;
enum class Up { NOT_ADF, GOOD, BUSY, UNSAVED }; static Up up = Up::NOT_ADF;
static void uploadPart() {
  HTTPUpload &u = web.upload();
  if (u.status == UPLOAD_FILE_START) {
    const int size = web.clientContentLength();     // of the whole form, a little more than the disk
    upLen = 0; upName = u.filename; upDrive = two && web.arg("drive") == "1";
    up = size < (int)GwDrive::ADF_SIZE || size > (int)GwDrive::ADF_SIZE + 4096 ? Up::NOT_ADF : loads || panelHas || listHas ? Up::BUSY : claim(upDrive) ? Up::GOOD : Up::UNSAVED;
  } else if (u.status == UPLOAD_FILE_WRITE && up == Up::GOOD) {
    if (upLen + u.currentSize > GwDrive::ADF_SIZE) up = Up::NOT_ADF;
    else { memcpy(disk[spareFor(upDrive)] + upLen, u.buf, u.currentSize); upLen += u.currentSize; }
  } else if (u.status == UPLOAD_FILE_ABORTED) up = Up::NOT_ADF;
}
static void uploadDone() {
  const Up was = up; up = Up::NOT_ADF;
  int d;
  if (!whichDrive(d)) return;
  if (was == Up::UNSAVED) { refuseUnsaved(); return; }
  if (was == Up::BUSY) { refuseBusy(); return; }
  if (was != Up::GOOD || upLen != GwDrive::ADF_SIZE) return refuse(400, "not an ADF of 880 KB", "not_adf");
  insertDisk(d, upName, "");
  json(statusJson());
}

// ---- the NAS ---------------------------------------------------------------------------
struct Job {
  enum Kind { LIST, FILE, LOAD, PROBE, DISK } kind;
  String path, host, user, pass, dir;   // copies: the settings may change meanwhile
  uint16_t port; bool https;
  bool browser;                     // false: the last disk, after a restart
  WiFiClient client;                // waits for the answer
  bool ok = false, original = false, fromSave = false; int drive = 0; String err;
  Job(Kind k, const String &p, bool b) : kind(k), path(p), host(nasHost), user(nasUser), pass(nasPass), dir(nasDir),
                                         port(nasPort), https(nasHttps), browser(b) { if (b) client = web.client(); }
  NasServer server() const { return {host, user, pass, dir, port, https}; }
};
static QueueHandle_t jobs;
static Nas nas;                     // for nasTask only
static Job *volatile fetched;       // a LOAD that is done, for the net task
static bool ask(Job::Kind kind, const String &path, bool browser = true, bool original = false, int d = 0) {
  Job *j = new Job(kind, path, browser);
  j->original = original; j->drive = d;
  if (kind == Job::LOAD) loads++;
  // a disk goes before the lists and pictures
  if (kind == Job::LOAD ? xQueueSendToFront(jobs, &j, 0) : uxQueueSpacesAvailable(jobs) > 4 && xQueueSend(jobs, &j, 0)) return true;
  if (kind == Job::LOAD) loads--;
  delete j;
  if (browser) refuse(503, "too much asked of the NAS at once", "busy");
  return false;
}
// The answers of the nas task: the web server has let go of the connection by then.
static void sendAll(WiFiClient &c, const String &s) { sendAll(c, (const uint8_t *)s.c_str(), s.length()); }
static void head(WiFiClient &c, int code, const char *type, const char *cache = "no-store") {
  sendAll(c, "HTTP/1.1 " + String(code) + (code == 200 ? " OK" : " Error") + "\r\nContent-Type: " + type + "\r\nCache-Control: " + cache +
    "\r\nConnection: close\r\n\r\n");
}
static void refuse(WiFiClient &c, int code, const char *err, const char *id) {
  head(c, code, "application/json");
  sendAll(c, "{\"error\":" + quoted(err) + ",\"code\":\"" + id + "\"}");
}
static bool nasReady() {
  if (nasOn && nasHost.length()) return true;
  refuse(409, "First fill in your NAS under More > WebDAV", "nas_off");
  return false;
}
static bool nasPathOk(String &p) {
  p = web.hasArg("path") ? web.arg("path") : String("/");
  bool ok = p.startsWith("/") && p.indexOf("/..") < 0 && p.length() < 256;
  for (unsigned i = 0; ok && i < p.length(); i++) ok = (uint8_t)p[i] >= 0x20;
  if (!ok) refuse(400, "not a NAS path", "bad_path");
  return ok;
}
// The arena: records (size, dir, name) from the start, their offsets from the end.
struct List { size_t used = 0, n = 0; bool full = false; uint32_t *at(size_t i) { return (uint32_t *)(arena + ARENA) - 1 - i; } };
static void listAdd(List &l, const Propfind::Item &e) {
  if (e.name[0] == '.') return;
  const size_t need = (5 + e.name.size() + 1 + 3) & ~3u;
  if (l.used + need + (l.n + 1) * 4 > ARENA) { l.full = true; return; }
  uint8_t *p = arena + l.used;
  memcpy(p, &e.size, 4); p[4] = e.dir; strcpy((char *)p + 5, e.name.c_str());
  *l.at(l.n++) = l.used;
  l.used += need;
}
// The list as JSON, in pieces, to whoever wants it: the browser, a checksum, the flash.
template <class Out> static void emitList(List &l, const String &path, bool kept, Out out) {
  const uint32_t *first = l.at(l.n) + 1;
  String o = "{\"path\":" + quoted(path);
  for (int dir = 1; dir >= 0; dir--) {
    o += dir ? ",\"dirs\":[" : "],\"files\":[";
    bool any = false;
    for (size_t i = 0; i < l.n; i++) {
      const uint8_t *p = arena + first[i];
      if (p[4] != dir) continue;
      if (any) o += ',';
      any = true;
      if (dir) o += quoted((const char *)p + 5);
      else { uint32_t size; memcpy(&size, p, 4); o += "{\"name\":" + quoted((const char *)p + 5) + ",\"size\":" + size + "}"; }
      if (o.length() > 2000) { out(o); o = ""; }
    }
  }
  out(o + "],\"truncated\":" + yes(l.full) + (kept ? ",\"cached\":true}" : "}"));
}
static ListCache kept;
static uint32_t serverId(const String &host, uint16_t port, bool https, const String &user, const String &dir) {
  const String s = host + "\n" + port + "\n" + https + "\n" + user + "\n" + dir;
  return ListCache::sum(0, s.c_str(), s.length());
}
// Writing flash holds up everything for a moment, so not while the Amiga reads, and only a list that changed.
static void keepList(Job &j, List &l) {
  const uint32_t id = serverId(j.host, j.port, j.https, j.user, j.dir), reads = drive.stats.reads;
  uint32_t len = 0, crc = 0;
  emitList(l, j.path, true, [&](const String &o) { crc = ListCache::sum(crc, o.c_str(), o.length()); len += o.length(); });
  if (kept.same(id, len, crc)) return;
  delay(300);
  if (drive.stats.reads != reads || !kept.start(len)) return;
  emitList(l, j.path, true, [&](const String &o) { kept.add(o.c_str(), o.length()); });
  kept.finish(id);
}
static void doList(Job &j) {
  List l;
  if (!nas.list(j.server(), j.path, [&](const Propfind::Item &e) { listAdd(l, e); })) return refuse(j.client, 502, nas.error.c_str(), "nas");
  uint32_t *first = l.at(l.n) + 1;
  std::sort(first, first + l.n, [](uint32_t a, uint32_t b) { return strcasecmp((char *)arena + a + 5, (char *)arena + b + 5) < 0; });
  head(j.client, 200, "application/json");
  emitList(l, j.path, false, [&](const String &o) { sendAll(j.client, o); });
  if (j.path == "/" && l.n && !l.full) { j.client.stop(); keepList(j, l); }
}
static const char *fileType(String low) {
  low.toLowerCase();
  return low.endsWith(".png") ? "image/png" : low.endsWith(".jpg") || low.endsWith(".jpeg") ? "image/jpeg" :
         low.endsWith(".nfo") || low.endsWith(".rtfm") || low.endsWith(".txt") ? "text/plain; charset=utf-8" : nullptr;
}
static void doFile(Job &j) {        // a cover, or a game's notes
  const char *type = fileType(j.path);
  size_t len = 0;
  if (!nas.get(j.server(), j.path, 0, [&](const uint8_t *d, size_t n) {
        if (len + n > ARENA) return false;
        memcpy(arena + len, d, n); len += n;
        return true; })) return refuse(j.client, 502, nas.error.c_str(), "nas");
  head(j.client, 200, type, "max-age=86400");
  if (type[0] == 'i') return sendAll(j.client, arena, len);
  String t;                         // notes are Latin-1 (Amiga); the page reads UTF-8
  for (size_t i = 0; i < len && t.length() < 4096; i++) {
    const uint8_t c = arena[i];
    if (c >= 0xA0) { t += (char)(0xC0 | c >> 6); t += (char)(0x80 | (c & 0x3F)); }
    else if (c == '\n' || c == '\t' || (c >= 0x20 && c < 0x7F)) t += (char)c;
  }
  sendAll(j.client, t);
}
// The changes of one disk to the NAS: first under another name, so that a transfer that breaks off leaves the save of
// last time as it was.
static bool doSave(int k) {
  Image &m = image[k];
  const uint32_t w = m.writes;
  const String to = m.path + ".save", part = to + ".tmp";
  uint8_t map[SaveFile::MAP];
  { Locked l; memcpy(map, m.map, sizeof map); }
  SaveFile::Writer file(map, disk[k], m.crc);
  bool ok = nas.put(m.server, part, SaveFile::size(map), [&](uint8_t *p, size_t n) { file.read(p, n); }, [&] { file.rewind(); });
  if (ok && m.writes != w) return false;          // the Amiga went on writing: once more, when it is done
  ok = ok && nas.move(m.server, part, to);
  if (ok) { m.saved = w; m.fromSave = true; saves = saves + 1; saveError[0] = 0; }
  else { strlcpy(saveError, nas.error.c_str(), sizeof saveError); saveRetry = (millis() + 10000) | 1; }
  return ok && !m.pending();
}
static void saveDue() {
  if (saveRetry && (int32_t)(millis() - saveRetry) < 0) return;
  saveRetry = 0;
  for (int k : {1 - inDrive, (int)inDrive})     // first the one that has left the drive
    if (image[k].pending() && ((two ? !slot[k].loaded : k != inDrive) || restartAt || millis() - image[k].at > 3000)) { doSave(k); return; }
}
static volatile int claimAsked = -1; static volatile bool claimed;
static bool claimFromNas(int d) { claimAsked = d; while (claimAsked >= 0) delay(1); return claimed; }     // the net task owns the drives
// The free memory for a disk, for the list of the NAS disk. DF1 is off then.
static constexpr int FOR_LIST = 2;
static bool claimForList() {
  for (int i = 0; i < 40; i++, delay(500)) {
    if (claimFromNas(FOR_LIST)) return true;
    const int k = spareFor(0);
    if (image[k].pending()) doSave(k);
  }
  return false;
}
static void doLoad(Job &j) {
  const int k = spareFor(j.drive);
  Image &m = image[k];
  if (m.pending() && !doSave(k)) {
    j.err = m.path.length() && saveError[0] ? String("the changes to the disk before are not on the NAS yet: ") + saveError : String("the Amiga is still writing to the disk before, try again in a moment");
    return;
  }
  size_t len = 0;
  bool mine = false, late = false;   // the old disk stays in its drive until the first bytes of the new one are here
  j.ok = nas.get(j.server(), j.path, GwDrive::ADF_SIZE, [&](const uint8_t *d, size_t n) {
    if (!mine) {
      if (!claimFromNas(j.drive)) { late = true; return false; }
      mine = true; m.crc = 0; memset(m.map, 0, sizeof m.map);
    }
    if (len + n > GwDrive::ADF_SIZE) return false;
    memcpy(disk[k] + len, d, n); len += n;
    m.crc = esp_rom_crc32_le(m.crc, d, n);
    return true; }) && len == GwDrive::ADF_SIZE;
  if (late) { j.err = "the Amiga is still writing to the disk before, try again in a moment"; return; }
  j.err = nas.error.length() ? nas.error : String("the transfer broke off");
  if (j.ok && !j.original) {
    SaveFile::Reader file(disk[k]);
    const bool there = nas.get(j.server(), j.path + ".save", 0, [&](const uint8_t *d, size_t n) { return file.feed(d, n); });
    if (there || !nas.missing()) {  // never on without it: the game would start afresh, and save over it
      j.ok = j.fromSave = there && file.complete() && file.original() == m.crc;
      if (j.ok) memcpy(m.map, file.map(), sizeof m.map);
      else j.err = !there && nas.error != "wrong size" ? "your saved version: " + nas.error : file.complete() ? String("your saved version belongs to another disk than the one on the NAS now") : String("your saved version is damaged");
    }
  }
  if (!j.ok && mine && two) { if (j.err == "wrong size") j.err = "not an ADF of 880 KB"; j.err += String(j.drive ? "; DF1" : "; DF0") + " is empty now"; }
}
static void doProbe(Job &j) {
  const bool there = nas.list(j.server(), "/", [](const Propfind::Item &) {});
  head(j.client, 200, "application/json");
  sendAll(j.client, String("{\"ok\":true,\"connected\":") + yes(there) + ",\"error\":" + quoted(nas.error) + "}");
}
// ---- the NAS as a disk ------------------------------------------------------------------
static DiskList diskList;
enum class DiskIs { OFF, NONE, BUSY, READY, FAILED };     // NONE: no list yet
static volatile DiskIs diskIs = DiskIs::OFF; static volatile bool diskAsked = false, diskFull = false;
static volatile uint32_t diskSeen = 0; static char diskError[96] = "";
static NasServer diskServer; static String diskBase;     // of the list in use: the settings may have changed since
static bool diskPart(uint32_t e, uint32_t size, uint32_t from, uint32_t n, uint8_t *to) {
  const bool ok = nas.part(diskServer, diskBase + NetDisk::view.path(e).c_str(), size, from, n, to);
  strlcpy(diskError, ok ? "" : nas.error.c_str(), sizeof diskError);
  return ok;
}
static uint32_t diskId(const String &folder) { return serverId(nasHost, nasPort, nasHttps, nasUser, nasDir + "\n" + folder); }
static String diskJson() {
  static const char *const names[] = {"off", "none", "busy", "ready", "failed"};
  const FatView &v = NetDisk::view;
  return String("{\"on\":") + yes(diskOn) + ",\"state\":\"" + names[(int)diskIs] + "\",\"path\":" + quoted(diskDir) + ",\"files\":" + (diskIs == DiskIs::BUSY ? diskSeen : v.top.n ? v.top.n - 1 : 0) +
    ",\"mb\":" + v.top.used / 32 + ",\"full\":" + yes(diskFull) + ",\"in\":" + yes(NetDisk::present) + ",\"commands\":" + NetDisk::commands + ",\"blocks\":" + NetDisk::blocks +
    ",\"failed\":" + NetDisk::failures + ",\"usb\":[" + NetDisk::life + "," + NetDisk::waitNas + "," + NetDisk::waitHost + "," + NetDisk::refused + "," + NetDisk::again + "],\"error\":" + quoted(diskError) + "}";
}
static void answer(Job *j) {
  if (j->client.connected()) {      // a browser that has moved on needs no answer
    if (j->kind == Job::LIST) doList(*j); else if (j->kind == Job::FILE) doFile(*j); else doProbe(*j);
  }
  j->client.stop();
  delete j;
}
// Walks through all folders. A list that differs from the one in use goes to flash, and the board starts anew with it:
// Linux never looks again at a disk it has open.
static void doDisk(Job &j) {
  diskIs = DiskIs::BUSY; diskSeen = 0; diskError[0] = 0;
  if (!claimForList()) { strlcpy(diskError, "a disk is on its way, or not saved yet: try again", sizeof diskError); diskIs = DiskIs::FAILED; return; }
  uint8_t *mem = disk[spareFor(0)];
  static_assert(DiskList::ROOM <= GwDrive::ADF_SIZE, "the list is made in the memory of a disk");
  FatList l(mem, DiskList::ROOM);
  const String base = j.path == "/" ? String() : j.path;
  const uint32_t id = diskId(j.path);
  for (uint32_t i = 0; i < l.n(); i++) {
    if (!l.isDir(i)) continue;
    l.begin(i);
    if (l.full) continue;           // an empty folder: this one did not fit any more
    const String p = base + l.path(i).c_str();
    if (!nas.list(j.server(), p, [&](const Propfind::Item &e) {
          if (e.name[0] == '.' || e.name[0] == '@' || e.name == "#recycle") return;      // what a NAS keeps for itself
          l.add(e.name, e.size, e.dir); diskSeen = l.n() - 1; })) {
      strlcpy(diskError, nas.error.c_str(), sizeof diskError); diskIs = DiskIs::FAILED;
      return;
    }
    l.drawers();
    // what cannot wait for minutes: the disk itself, saving, the pages of the browser. No LOAD comes while listHas is set.
    if (NetDisk::on) NetDisk::serve(diskPart);
    saveDue();
    for (Job *b; xQueuePeek(jobs, &b, 0) && (!b || b->kind != Job::LOAD);) { xQueueReceive(jobs, &b, 0); if (b) answer(b); }
  }
  const size_t len = l.finish();
  prefs.putBool("ndfull", l.full);
  if (diskDir != j.path) { diskDir = j.path; prefs.putString("ndpath", j.path); }    // only a folder that is there
  if (diskList.data && NetDisk::on && id == diskList.server() && diskList.crc() == esp_rom_crc32_le(0, mem, len)) { diskFull = l.full; diskIs = DiskIs::READY; return; }
  NetDisk::present = false;          // the old list may be where the new one goes
  delay(100);
  if (!diskList.write(id, mem, len)) { strlcpy(diskError, "the list could not be stored", sizeof diskError); diskIs = DiskIs::FAILED; return; }
  restartAt = millis() | 1;
}
static void nasTask(void *) {
  for (;;) {
    Job *j;
    saveDue();
    if (NetDisk::on && joined()) NetDisk::serve(diskPart);
    if (!xQueueReceive(jobs, &j, pdMS_TO_TICKS(500))) { nas.idle(); continue; }
    if (!j) continue;               // the NAS disk wants something
    if (j->kind == Job::DISK) { doDisk(*j); listHas = restartAt; diskAsked = false; delete j; continue; }
    if (j->kind == Job::LOAD) {     // the net task puts it in the drive and answers
      doLoad(*j);
      fetched = j;
      while (fetched) delay(2);
      continue;
    }
    answer(j);
  }
}
static bool triedLast[2] = {};      // a choice made by hand goes before the disk of last time
static uint32_t lastNext = 0; static int lastTries[2] = {};
static void loadsDone() {
  if (claimAsked == FOR_LIST) { claimed = !two && !loads && !panelHas && !unsaved(0); if (claimed) listHas = true; claimAsked = -1; }
  if (claimAsked >= 0) { claimed = claim(claimAsked); claimAsked = -1; }
  Job *j = fetched;
  if (!j) return;
  if (j->ok && (j->browser || !triedLast[j->drive])) { const NasServer s = j->server(); insertDisk(j->drive, j->path.substring(j->path.lastIndexOf('/') + 1), j->path, &s, j->original, j->fromSave); }
  if (j->browser) {
    if (j->ok) { head(j->client, 200, "application/json"); sendAll(j->client, statusJson()); }
    else if (j->err == "wrong size") refuse(j->client, 400, "not an ADF of 880 KB", "not_adf");
    else refuse(j->client, 502, j->err.c_str(), "nas");
    j->client.stop();
  } else if (j->ok || ++lastTries[j->drive] == 5) triedLast[j->drive] = true;
  lastNext = millis() + 3000;
  delete j;
  loads--;
  fetched = nullptr;
}
static void nasList() {
  String path;
  if (!nasReady() || !nasPathOk(path)) return;
  size_t len;                       // the main folder comes from flash, unless the page asks for a fresh one
  const uint8_t *p = path == "/" && web.arg("fresh") != "1" ? kept.get(serverId(nasHost, nasPort, nasHttps, nasUser, nasDir), len) : nullptr;
  if (p) { web.sendHeader("Cache-Control", "no-store"); return blob("application/json", p, len); }
  ask(Job::LIST, path);
}
static void nasFile() {
  String path;
  if (!nasReady() || !nasPathOk(path)) return;
  if (!fileType(path)) return refuse(400, "not a cover or notes", "bad_path");
  ask(Job::FILE, path);
}
static void nasLoad() {
  String path; int d;
  if (!whichDrive(d) || !nasReady() || !nasPathOk(path)) return;
  if (panelHas || listHas) { refuseBusy(); return; }
  triedLast[d] = true;
  ask(Job::LOAD, path, true, web.arg("original") == "1", d);
}
static void nasSettings() {
  json(String("{\"enabled\":") + yes(nasOn) + ",\"https\":" + yes(nasHttps) + ",\"host\":" + quoted(nasHost) + ",\"port\":" + nasPort +
    ",\"user\":" + quoted(nasUser) + ",\"path\":" + quoted(nasDir) + ",\"pass_set\":" + yes(nasPass.length()) + "}");
}
static void nasConfig() {
  String h = web.arg("host"), p = web.arg("path"), u = web.arg("user");
  int prt = web.arg("port").toInt();
  bool https = web.arg("https") == "1";
  h.trim(); p.trim();
  if (h.startsWith("http://")) { h = h.substring(7); https = false; }
  if (h.startsWith("https://")) { h = h.substring(8); https = true; }
  const int slash = h.indexOf('/');
  if (slash >= 0) { if (p.length() < 2) p = h.substring(slash); h = h.substring(0, slash); }
  const int colon = h.indexOf(':');
  if (colon >= 0) { prt = h.substring(colon + 1).toInt(); h = h.substring(0, colon); }
  if (!p.startsWith("/")) p = "/" + p;
  if (prt < 1 || prt > 65535) prt = https ? 443 : 80;
  bool ok = h.length() <= 64 && u.length() <= 64 && u.indexOf(':') < 0 && web.arg("pass").length() <= 64 && p.length() <= 128;
  for (const String &s : {h, p, u, web.arg("pass")}) for (char c : s) ok = ok && (uint8_t)c >= 0x20;
  if (!ok) return refuse(400, "host, user and password up to 64 characters, the folder up to 128", "bad_config");
  // the kept password only goes to the server it was given for
  if (web.arg("pass").length()) nasPass = web.arg("pass"); else if (h != nasHost) nasPass = "";
  nasOn = web.arg("on") == "1"; nasHttps = https; nasPort = prt; nasHost = h; nasUser = u; nasDir = p;
  prefs.putBool("don", nasOn); prefs.putBool("dhttps", nasHttps); prefs.putUShort("dport", nasPort);
  prefs.putString("dhost", nasHost); prefs.putString("duser", nasUser); prefs.putString("dpass", nasPass); prefs.putString("dpath", nasDir);
  if (nasOn && nasHost.length()) ask(Job::PROBE, "/");
  else json("{\"ok\":true,\"connected\":false,\"error\":\"\"}");
}

// ---- small things the app asks for --------------------------------------------------------
static void favsJson() {
  String o = "{\"favs\":[";
  for (int a = 0, b; (b = favs.indexOf('\n', a)) >= 0; a = b + 1) { if (a) o += ','; o += quoted(favs.substring(a, b)); }
  json(o + "]}");
}
static void favSet() {
  const String line = web.arg("path") + "\n";
  if (line.length() < 2 || line.indexOf('\n') != (int)line.length() - 1) return refuse(400, "path missing", "bad_path");
  String all = "\n" + favs;
  all.replace("\n" + line, "\n");
  all = all.substring(1);
  if (web.arg("on") == "1") all += line;
  if (all.length() > 3900) return refuse(507, "too many favourites", "full");
  favs = all; prefs.putString("favs", favs);
  favsJson();
}
static void skinJson() { json(skin.length() ? skin : String("{\"name\":\"NEO\",\"tokens\":{}}")); }
static void skinSet() {
  const String b = web.arg("plain");
  if (b.length() > 1024 || !b.startsWith("{") || !b.endsWith("}")) return refuse(400, "a skin of up to 1 KB", "bad_skin");
  skin = b; prefs.putString("skin", skin);
  skinJson();
}
// ---- Wi-Fi networks and updates --------------------------------------------------------
static WiFiClient scanFor; static bool scanning = false, scanRuns = false; static uint32_t scanAt;
// The radio refuses to look around while it tries to join, so a scan stops that first.
static void scanStart() {
  if (!joined()) esp_wifi_disconnect();
  scanRuns = WiFi.scanNetworks(true, false, false, 120) != WIFI_SCAN_FAILED; scanAt = millis();
}
static int scanTries = 0;
static void scan() {                // looking around takes seconds: the answer comes from scanDone
  if (scanning) scanFor.stop();
  else { scanTries = 0; scanStart(); }
  scanning = true; scanFor = web.client();
}
static void scanDone() {
  if (!scanning) return;            // scanComplete() itself gives up too early when we are on a network
  if (!scanRuns && scanTries < 10) {
    if (millis() - scanAt > 300) { scanTries++; scanStart(); }
    return;
  }
  if (scanRuns && !(WiFi.getStatusBits() & WIFI_SCAN_DONE_BIT) && millis() - scanAt < 12000) return;
  const int n = scanRuns ? WiFi.scanComplete() : -1;
  if (n < 0) { head(scanFor, 503, "application/json"); sendAll(scanFor, "{\"ok\":false,\"error\":\"the search did not start, try again\"}"); scanFor.stop(); scanning = false; return; }
  String o = "{\"networks\":[";
  for (int i = 0; i < n; i++) o += String(i ? "," : "") + "{\"ssid\":" + quoted(WiFi.SSID(i)) + ",\"rssi\":" + WiFi.RSSI(i) + "}";
  WiFi.scanDelete();
  head(scanFor, 200, "application/json"); sendAll(scanFor, o + "]}");
  scanFor.stop(); scanning = false;
}
static uint32_t apSince = 0, lostSince = 0; static bool joinNow = false;
static void saveWifi() {
  const String s = web.arg("ssid"), p = web.arg("pass");
  if (!s.length() || s.length() > 32 || p.length() > 63) return json("{\"ok\":false,\"error\":\"no network chosen\"}", 400);
  ssid = s; wifiPass = p;
  prefs.putString("ssid", ssid); prefs.putString("wpass", wifiPass);
  if (!prefs.isKey("txp")) prefs.putChar("txp", txPower);          // the power that this phone could join with
  prefs.remove("gw");
  json("{\"ok\":true}");
  joinNow = true;
}
static void otaPart() {
  HTTPUpload &u = web.upload();
  if (u.status == UPLOAD_FILE_START) Update.begin(UPDATE_SIZE_UNKNOWN);
  else if (u.status == UPLOAD_FILE_WRITE) Update.write(u.buf, u.currentSize);
  else if (u.status == UPLOAD_FILE_END) Update.end(true);
  else Update.abort();
}
static void restartSoon() { restartAt = millis() | 1; }     // netTask does it, after what is still to be saved
static bool cannotSave(int d) { const Image &m = image[bufferOf(d)]; return slot[d].loaded && (!m.path.length() || m.original); }
static void changeProtect(int d, bool on) {
  const int k = bufferOf(d);
  protect[d] = on; prefs.putBool(WP[d], on);
  if (slot[d].loaded) { Locked l; drives[d]->insert(disk[k], canWrite(k), image[k].map); }   // the Amiga looks at the tab when a disk goes in
}
static void setProtect() {
  const bool on = web.arg("on") != "0";
  int d;
  if (!whichDrive(d)) return;
  if (!on && cannotSave(d))
    return refuse(409, image[bufferOf(d)].original ? "this is the original: load your own version to go on with it" : "only a disk from the NAS can be saved", "cannot_save");
  changeProtect(d, on);
  json(statusJson());
}
static void setSecondDrive() {
  const bool on = web.arg("on") == "1";
  if (on && diskOn) return refuse(409, dutch ? "Zet eerst de NAS als schijf uit: samen past niet op de USB-stekker" : "First switch off the NAS as a disk: the USB plug has no room for both", "netdisk_on");
  prefs.putBool("df1", on);
  json(String("{\"ok\":true,\"on\":") + yes(on) + ",\"next\":" + quoted(on == two ? "" : dutch ? "OMEGA-Floppy herstart nu. Zet daarna TheA1200 uit en aan." : "OMEGA-Floppy restarts now. Then switch TheA1200 off and on.") + "}");
  if (on != two) restartSoon();
}

static void askDisk(const String &folder) { if (!diskAsked) { diskAsked = true; if (!ask(Job::DISK, folder, false)) diskAsked = false; } }
static void setDisk() {
  const bool on = web.arg("on") == "1";
  String p = diskDir;
  if (on) {
    if (two) return refuse(409, dutch ? "Zet eerst DF1 uit: samen past niet op de USB-stekker" : "First switch off DF1: the USB plug has no room for both", "df1_on");
    if (!nasReady() || !nasPathOk(p)) return;
    while (p.length() > 1 && p.endsWith("/")) p.remove(p.length() - 1);
    if (diskAsked) return refuse(409, "the folders are being read already", "busy");
  }
  prefs.putBool("ndisk", on); diskOn = on;
  if (on) askDisk(p); else if (NetDisk::on) restartSoon(); else diskIs = DiskIs::OFF;
  json(diskJson());
}
// At the start there may be no list for this folder yet: then once, when there is Wi-Fi.
static void diskLoop() {
  static bool tried = false;
  if (tried || loads || !joined() || diskIs != DiskIs::NONE) return;
  tried = true;
  askDisk(diskDir);
}

static void routes() {
  static const char *wanted[] = {"If-None-Match"};
  web.collectHeaders(wanted, 1);
  web.on("/", HTTP_GET, [] { page(appPage, appPageEnd); });
  web.on("/wifi", HTTP_GET, [] { page(wifiPage, wifiPageEnd); });
  web.on("/fonts/inter-latin.woff2", HTTP_GET, [] { web.sendHeader("Cache-Control", "max-age=604800"); blob("font/woff2", font, fontEnd - font); });
  web.on("/api/system/info", HTTP_GET, infoJson);
  web.on("/api/drive", HTTP_GET, [] { json(String("{\"motor\":false,\"cylinder\":") + drive.cyl + ",\"head\":" + drive.head + "}"); });
  web.on("/api/drive/source", HTTP_GET, [] { json("{\"df0\":{\"stick\":\"\",\"nas\":" + quoted(slot[0].nas) + "},\"df1\":{\"stick\":\"\",\"nas\":" + quoted(slot[1].nas) + "}}"); });
  web.on("/api/favs", HTTP_GET, favsJson);
  web.on("/api/favs", HTTP_POST, favSet);
  web.on("/api/skin", HTTP_GET, skinJson);
  web.on("/api/skin", HTTP_POST, skinSet);
  web.on("/api/lang", HTTP_POST, [] { dutch = web.arg("l") == "nl"; prefs.putBool("nl", dutch); json("{\"ok\":true}"); });
  web.on("/status", HTTP_GET, [] { json(statusJson()); });
  web.on("/upload", HTTP_POST, uploadDone, uploadPart);
  web.on("/eject", HTTP_POST, [] { int d; if (!whichDrive(d)) return; triedLast[d] = true; ejectDisk(d); json(statusJson()); });
  web.on("/api/disk/wp", HTTP_POST, setProtect);
  web.on("/api/df1", HTTP_POST, setSecondDrive);
  web.on("/api/netdisk", HTTP_POST, setDisk);
#ifdef NETDISK_TEST
  web.on("/api/netdisk/lose", HTTP_POST, [] { NetDisk::heal = web.arg("heal") == "1"; NetDisk::lose = true; json("{}"); });
#endif
  web.on("/api/testdisk", HTTP_POST, [] {
    int d;
    if (!whichDrive(d)) return;
    if (loads || panelHas || listHas) { refuseBusy(); return; }
    if (!claim(d)) { refuseUnsaved(); return; }
    makeTestDisk(disk[spareFor(d)], bootBin, bootBinEnd - bootBin); insertDisk(d, "Test disk", ""); if (!d) prefs.remove("last"); json(statusJson()); });
  web.on("/api/dav/status", HTTP_GET, nasSettings);
  web.on("/api/dav/config", HTTP_POST, nasConfig);
  web.on("/api/dav/list", HTTP_GET, nasList);
  web.on("/api/dav/file", HTTP_GET, nasFile);
  web.on("/api/dav/load", HTTP_POST, nasLoad);
  web.on("/scan", HTTP_GET, scan);
  web.on("/api/txpower", HTTP_POST, [] {
    const long q = web.arg("q").toInt();
    if (q < 8 || q > 80) return refuse(400, "q: 8 to 80 quarter dBm", "bad_power");
    txPower = q; prefs.putChar("txp", q); json("{\"txpower\":" + String(q) + "}"); });
  web.on("/api/pace", HTTP_POST, [] {
    const long k = web.arg("kb").toInt();
    if (!web.hasArg("kb") || k < 0 || (k && k < 150) || k > 1000) return refuse(400, "kb: 0, or 150 to 1000", "bad_pace");
    pace = k; prefs.putUShort("pace", k); json("{\"pace\":" + String(k) + "}"); });
  web.on("/savewifi", HTTP_POST, saveWifi);
  web.on("/api/mouse", HTTP_POST, [] {
    const bool on = web.arg("on") == "1";
    { Preferences m; m.begin("mouse", false); m.putBool("on", on); }
    json("{\"ok\":true}"); if (on != mouseIn) restartSoon(); });
  web.on("/api/mouse/pair", HTTP_POST, [] { if (!mouseIn) return refuse(409, "the mouse is off", "mouse_off"); BleMouse::pair(); json("{\"ok\":true}"); });
  web.on("/api/mouse/forget", HTTP_POST, [] { if (mouseIn) BleMouse::forget(); json("{\"ok\":true}"); });
  web.on("/api/system/ota", HTTP_POST, [] {
    if (Update.hasError() || !Update.isFinished()) return refuse(400, Update.errorString(), "ota");
    json("{\"ok\":true}"); restartSoon(); }, otaPart);
  web.on("/api/system/reboot", HTTP_POST, [] { json("{\"ok\":true}"); restartSoon(); });
  web.on("/flash", HTTP_POST, [] { if (pending()) return refuse(409, "not everything is on the NAS yet", "unsaved"); json("{\"ok\":true}"); delay(500); toBootloader(); });
  web.onNotFound([] {               // a phone that looks for the internet finds the Wi-Fi page
    if (apOn && !joined() && web.method() == HTTP_GET) { web.sendHeader("Location", "http://192.168.4.1/wifi"); return web.send(302, "text/plain", ""); }
    refuse(404, "not found", "not_found"); });
  web.begin();
}

// ---- Wi-Fi ----------------------------------------------------------------------------------
static void startAp() {
  apOn = true; apSince = millis();
  WiFi.mode(ssid.length() ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAP(NAME, AP_PASS);
  esp_wifi_set_max_tx_power(txPower);   // wifiLoop only looks after it once there is a home network
  WiFi.setSleep(mouseIn);
  dns.start(53, "*", WiFi.softAPIP());
}
// Look around and join the strongest access point of our network that has not been tried yet. (The radio's own
// choice by signal does not do: it was seen to take one of -91 dBm with one of -70 next to it.)
static uint8_t tried[6][6]; static int triedN = 0;
static bool joinStrongest() {
  const int found = WiFi.scanNetworks(false, false, false, 150);
  int best = -1;
  for (int i = 0; i < found; i++) {
    if (WiFi.SSID(i) != ssid || (best >= 0 && WiFi.RSSI(i) <= WiFi.RSSI(best))) continue;
    bool seen = false;
    for (int k = 0; k < triedN; k++) seen = seen || !memcmp(tried[k], WiFi.BSSID(i), 6);
    if (!seen) best = i;
  }
  uint8_t to[6]; int channel = 0;
  if (best >= 0) { memcpy(to, WiFi.BSSID(best), 6); channel = WiFi.channel(best); }
  WiFi.scanDelete();
  if (best < 0) return false;
  if (joined()) { WiFi.disconnect(); delay(100); }
  WiFi.begin(ssid.c_str(), wifiPass.c_str(), channel, to);
  lostSince = millis();
  return true;
}
static void join() {
  triedN = 0;
  WiFi.mode(apOn ? WIFI_AP_STA : WIFI_STA);
  WiFi.setHostname(HOST);
  WiFi.setSleep(mouseIn);            // awake, so the page answers at once; with Bluetooth they take turns
  esp_wifi_set_max_tx_power(txPower);
  if (!joinStrongest()) WiFi.begin(ssid.c_str(), wifiPass.c_str());
  lostSince = millis();
}
// Two routers in one house can send out the same network name and yet be two networks. Then the drive
// would get another address now and then, and seem to be gone. So it remembers its network by the router's
// address and, when it lands on the other one, looks for an access point it has not tried yet.
static bool wrongNetwork() {
  const uint32_t gw = WiFi.gatewayIP(), home = prefs.getUInt("gw", 0);
  if (!home) prefs.putUInt("gw", gw);
  if (!home || gw == home) { triedN = 0; return false; }
  if (triedN >= 6) return false;                  // it is not there (any more): this one will do
  memcpy(tried[triedN++], WiFi.BSSID(), 6);
  if (joinStrongest()) return true;
  triedN = 6;
  return false;
}
static void wifiLoop() {
  static bool was = false;
  const uint32_t now = millis();
  if (joinNow) { joinNow = false; wifiError = 0; delay(300); WiFi.disconnect(); was = false; join(); return; }   // "now" is seconds old after the look around
  if (apOn) dns.processNextRequest();
  if (!ssid.length()) return;
  const bool is = joined();
  static uint32_t awake = 0;        // the radio's sleep comes back with a new mode or network
  if (now - awake > 2000) { awake = now; wifi_ps_type_t ps; if (esp_wifi_get_ps(&ps) == ESP_OK && ps != (mouseIn ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE)) esp_wifi_set_ps(mouseIn ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
    int8_t q; if (esp_wifi_get_max_tx_power(&q) == ESP_OK && abs(q - txPower) > 3) esp_wifi_set_max_tx_power(txPower); }
  if (is && !was && !scanning && wrongNetwork()) return;
  if (is && !was) { wifiError = 0; MDNS.end(); if (MDNS.begin(HOST)) MDNS.addService("http", "tcp", 80); apSince = now; }
  if (!is && was) lostSince = now;
  was = is;
  if (is && apOn && now - apSince > 60000) { dns.stop(); WiFi.softAPdisconnect(true); WiFi.mode(WIFI_STA); apOn = false; }
  if (!is && !apOn && now - lostSince > 20000) startAp();
  // Try again, but seldom while our own network is on: every try takes the radio away from it.
  if (!is && !scanning && dropAt && now - dropAt > (apOn ? 30000u : 2000u)) {
    dropAt = now;
    // The strongest access point may be one that turns us away, so from here on any will do.
    wifi_config_t c;
    if (esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK) {
      c.sta.bssid_set = false; c.sta.channel = 0;
      c.sta.scan_method = c.sta.scan_method == WIFI_FAST_SCAN ? WIFI_ALL_CHANNEL_SCAN : WIFI_FAST_SCAN;
      c.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
      esp_wifi_set_config(WIFI_IF_STA, &c);
    }
    esp_wifi_connect();
  }
}
// After a restart: the disk of last time, from the NAS.
static void lastDisk() {
  if (loads || panelHas || listHas || !joined() || (int32_t)(millis() - lastNext) < 0) return;
  for (int d = 0; d < 1 + two; d++) {
    if (triedLast[d]) continue;
    const String last = prefs.isKey(LAST[d]) ? prefs.getString(LAST[d]) : String();
    if (!last.length() || !nasOn) triedLast[d] = true; else { ask(Job::LOAD, last, false, false, d); return; }
  }
}
static void usbReport(const Port &p) {     // the port takes 64 bytes at a time
  const String o = statusJson() + "\n";
  const uint32_t t = millis();
  for (size_t i = 0; i < o.length() && millis() - t < 1000; delay(1)) { Locked l; const size_t n = min<size_t>(portRoom(p), o.length() - i); portWrite(p, (const uint8_t *)o.c_str() + i, n); i += n; portFlush(p); }
}
// The board is also a USB mouse, for a Bluetooth mouse or trackball.
// Not the core's USBHID: that shares its endpoint numbers with the serial port (IN 3 next to OUT 3, OUT 4 next to
// IN 4) and has an OUT endpoint that a mouse does not need. Here: one IN endpoint of its own, like a plain mouse.
static const uint8_t mouseReport[] = {TUD_HID_REPORT_DESC_MOUSE()};
static uint16_t mouseDescriptor(uint8_t *dst, uint8_t *itf) {
  const uint8_t d[TUD_HID_DESC_LEN] = {TUD_HID_DESCRIPTOR(*itf, tinyusb_add_string_descriptor("OMEGA mouse"), HID_ITF_PROTOCOL_NONE, sizeof mouseReport, 0x81, 8, 10)};
  *itf += 1;
  memcpy(dst, d, sizeof d);
  return sizeof d;
}
extern "C" uint8_t const *tud_hid_descriptor_report_cb(uint8_t) { return mouseReport; }
extern "C" uint16_t tud_hid_get_report_cb(uint8_t, uint8_t, hid_report_type_t, uint8_t *, uint16_t) { return 0; }
extern "C" void tud_hid_set_report_cb(uint8_t, uint8_t, hid_report_type_t, uint8_t const *, uint16_t) {}
static portMUX_TYPE mouseMux = portMUX_INITIALIZER_UNLOCKED;
static int sumX = 0, sumY = 0, sumW = 0; static uint8_t held = 0, told = 0;
static void mouseFlush() {          // in TinyUSB's own task
  if (!tud_hid_ready()) return;     // the packet before is not taken yet: tud_hid_report_complete_cb comes back here
  portENTER_CRITICAL(&mouseMux);
  const int8_t x = constrain(sumX, -127, 127), y = constrain(sumY, -127, 127), w = constrain(sumW, -127, 127);
  const uint8_t b = held; const bool any = x || y || w || b != told;
  sumX -= x; sumY -= y; sumW -= w; told = b;
  portEXIT_CRITICAL(&mouseMux);
  if (any) { if (tud_hid_mouse_report(0, b, x, y, w, 0)) mouseSent++; else mouseMissed++; }
}
extern "C" void tud_hid_report_complete_cb(uint8_t, uint8_t const *, uint16_t) { mouseFlush(); }
static void mouseMoved(int dx, int dy, int wheel, uint8_t buttons) {
  portENTER_CRITICAL(&mouseMux);
  sumX += dx; sumY += dy; sumW += wheel; held = buttons;
  portEXIT_CRITICAL(&mouseMux);
  if (tud_mounted()) usbd_defer_func([](void *) { mouseFlush(); }, nullptr, false);
}
// ---- the touchscreen (fleet.h) ---------------------------------------------------------
// Its task asks, the net task does it: the disk has one owner.
enum class Panel { NONE, STATE, RESERVE, INSERT, RELEASE, EJECT, PROTECT, WRITABLE };
static volatile Panel panelAsks = Panel::NONE;
static bool panelOk; static int panelDrive; static String panelName; static Fleet::State panelState;
static void panelWork() {
  const Panel p = panelAsks;
  if (p == Panel::NONE) return;
  panelOk = true;
  const int d = panelDrive;
  switch (p) {
    case Panel::STATE: panelState = {!d || two, slot[d].loaded, tud_mounted(), slot[d].loaded && !writable(d), slot[d].loadId, slot[d].name}; break;
    case Panel::RESERVE: panelOk = !loads && !panelHas && !listHas && claim(d); if (panelOk) panelHas = triedLast[d] = true; break;
    case Panel::INSERT: panelHas = false; insertDisk(d, panelName, ""); break;
    case Panel::RELEASE: panelHas = false; break;
    case Panel::EJECT: triedLast[d] = true; ejectDisk(d); break;
    case Panel::PROTECT: case Panel::WRITABLE:
      panelOk = slot[0].loaded && (p == Panel::PROTECT || !cannotSave(0));
      if (panelOk) changeProtect(0, p == Panel::PROTECT);
      break;
    default: break;
  }
  panelAsks = Panel::NONE;
}
static bool panelAsk(Panel p, int d = 0) { panelDrive = d; panelAsks = p; while (panelAsks != Panel::NONE) delay(2); return panelOk; }
static void startFleet() {
  Fleet::Drive d;
  d.state = [](int n) { panelAsk(Panel::STATE, n); return panelState; };
  d.reserve = [](int n) -> uint8_t * { return panelAsk(Panel::RESERVE, n) ? disk[spareFor(n)] : nullptr; };
  d.insert = [](int n, const String &name) { panelName = name; return panelAsk(Panel::INSERT, n); };
  d.release = [] { panelAsk(Panel::RELEASE); };
  d.eject = [](int n) { panelAsk(Panel::EJECT, n); };
  d.protect = [](bool on) { return panelAsk(on ? Panel::PROTECT : Panel::WRITABLE); };
  Fleet::begin(NAME, FW_VERSION, d);
}
static void netTask(void *) {
  for (;;) {
    if (wantFlash) toBootloader();
    if (wantReport >= 0) { const int p = wantReport; wantReport = -1; usbReport(port[p]); }
    uint32_t t = millis();
    auto timed = [&](int i) { const uint32_t n = millis(); if (n - t > slowest[i]) slowest[i] = n - t; t = n; };
    wifiLoop(); timed(0);
    web.serve(); timed(1);
    scanDone(); timed(2);
    loadsDone(); lastDisk(); diskLoop(); panelWork(); timed(3);
    if (restartAt && millis() - restartAt > 500 && (!pending() || millis() - restartAt > 45000)) ESP.restart();
    delay(2); timed(4);
  }
}

void setup() {
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);   // the serial port of the loader: off the bus
  driveLock = xSemaphoreCreateMutex();
  { Preferences m; m.begin("mouse", true); mouseIn = m.getBool("on", false); }
  readSettings();
  lastId = esp_random() >> 1;        // the touchscreen knows a disk by it, also after a restart of ours
  slot[0].loadId = slot[1].loadId = lastId;
  kept.begin();
  for (auto &d : disk) d = (uint8_t *)ps_malloc(GwDrive::ADF_SIZE);
  arena = (uint8_t *)ps_malloc(ARENA);
  const bool memory = disk[0] && disk[1] && arena;
  diskList.begin(diskId(diskDir));
  if (diskOn) {
    diskIs = DiskIs::NONE; diskFull = prefs.getBool("ndfull", false);
    const bool mine = nasOn && diskList.mine;
    if (mine && !diskList.data) strlcpy(diskError, diskList.why, sizeof diskError);
    else if (mine && !NetDisk::view.open(diskList.data)) strlcpy(diskError, "the list makes no sense", sizeof diskError);
    else if (mine && !NetDisk::memory()) strlcpy(diskError, "not enough memory", sizeof diskError);
    if (mine && diskError[0]) diskIs = DiskIs::FAILED;       // and not once more by itself: that could go on for ever
    if (mine && !diskError[0]) {
      diskIs = DiskIs::READY;
      diskServer = {nasHost, nasUser, nasPass, nasDir, nasPort, nasHttps};
      diskBase = diskDir == "/" ? String() : diskDir;
      NetDisk::on = true;            // before the first request for it can come
    } else NetDisk::view = FatView();
  }
  if (two) drives[1] = new GwDrive;
  if (memory && !prefs.isKey("last")) {           // a new board, or the test disk was in; after an eject it stays empty
    makeTestDisk(disk[0], bootBin, bootBinEnd - bootBin);
    drive.insertAtBoot(disk[0]);
    slot[0].loaded = true; slot[0].name = "Test disk";
  }
  WiFi.persistent(false);
  WiFi.setSleep(mouseIn);            // Bluetooth next to Wi-Fi needs the radio to take turns
  WiFi.setAutoReconnect(false);      // wifiLoop does it
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t i) {
    const uint8_t r = i.wifi_sta_disconnected.reason;
    dropAt = millis() | 1; lastReason = r; drops++;
    if (r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT || r == WIFI_REASON_HANDSHAKE_TIMEOUT || r == WIFI_REASON_AUTH_FAIL) wifiError = 1;
    else if (r == WIFI_REASON_NO_AP_FOUND) wifiError = 2;
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  if (ssid.length()) {
    WiFi.mode(WIFI_STA);             // the web server below needs the network code running, or the board crashes
    joinNow = true;                  // wifiLoop looks around first: that takes 2 s
  } else startAp();
  triedLast[0] = triedLast[1] = !memory;
  if (memory) routes();
  else { web.onNotFound([] { web.send(500, "text/plain", "no PSRAM on this board"); }); web.begin(); }
  jobs = xQueueCreate(24, sizeof(Job *));
  blobs = xQueueCreate(12, sizeof(Blob *));
  xTaskCreatePinnedToCore(blobTask, "blob", 4096, nullptr, 1, nullptr, 0);
  xTaskCreatePinnedToCore(nasTask, "nas", 12288, nullptr, 1, nullptr, 0);
  if (mouseIn) BleMouse::begin(NAME, mouseMoved);
  xTaskCreatePinnedToCore(netTask, "net", 10240, nullptr, 2, nullptr, 0);
  if (memory) startFleet();
  // Linux numbers serial ports in the order they come, and an OMEGA Modem on the same TheA1200 needs the first number.
  // It comes at 1.5 s, so we come later.
  while (millis() < 4000) delay(10);
  if (mouseIn) tinyusb_enable_interface(USB_INTERFACE_HID, TUD_HID_DESC_LEN, mouseDescriptor);
  tinyusb_enable_interface(USB_INTERFACE_CDC, TUD_CDC_DESC_LEN, cdcDescriptor);
  if (two) startSecondPort();
  if (NetDisk::on) NetDisk::begin([] { Job *none = nullptr; xQueueSendToFront(jobs, &none, 0); });
  USB.VID(0x1209); USB.PID(0x4D69);
  USB.manufacturerName("OMEGA"); USB.productName("Greaseweazle"); USB.serialNumber("GWOMEGA1");
  USB.begin();
  const esp_timer_create_args_t tick = {.callback = paceTick, .arg = nullptr, .dispatch_method = ESP_TIMER_TASK, .name = "pace", .skip_unhandled_events = true};
  esp_timer_handle_t timer;
  esp_timer_create(&tick, &timer); esp_timer_start_periodic(timer, 1000);
  // Coming later is not enough: a Linux that starts after us numbers what it finds in the order of the hub's sockets.
  // So when it has seen us we leave the bus and come back. The modem does the same and is back after 4 s, before us.
  // Not at once: a real Greaseweazle on the same hub, still to be numbered, would get the number we leave.
  while (!tud_mounted()) delay(5);
  delay(3000);
  if (stopUsb) return;
  tud_disconnect();
  delay(7000);
  NetDisk::present = NetDisk::on;     // not before: Linux would lose a disk it has just opened
  if (!stopUsb) tud_connect();
}
void loop() { vTaskDelete(nullptr); }
