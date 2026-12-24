// The Fleet of the Gotek touchscreen (github.com/mesarim/Gotek-Touchscreen-interface): the screen finds this drive on
// the home Wi-Fi, puts disks in it and takes them out. We present ourselves as "fluxdrive", the kind of drive the
// screen knows to hold one Amiga disk of 880 KB.
//
// Found:    a JSON line on UDP 51703 every 12 s, when the disk changes, and in answer to a screen's own.
// Commands: TCP 3333. A disk is its size (4 bytes, high byte first) and its bytes; the answer is 1 and the disk's
//           number (4 bytes, low byte first). Size FFFFFFFF means that a command byte follows. The answer 0 is no.
#pragma once
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_mac.h>
#include <esp_rom_crc.h>

namespace Fleet {
struct State { bool loaded, amiga, wp; uint32_t loadId; String disk; };
// What the drive does for us. All of it may wait for the task that owns the disk.
struct Drive {
  State (*state)();
  uint8_t *(*reserve)();                  // memory for a new disk, or null: not now
  bool (*insert)(const String &name);     // that memory holds a whole disk
  void (*release)();                      // it does not
  void (*eject)();
  bool (*protect)(bool on);
};
static Drive drv;
static const char *label, *version;
static constexpr uint32_t DISK = 901120;
static constexpr uint16_t FOUND = 51703, PORT = 3333;
static volatile uint32_t pushes = 0, heard = 0;

static String text(const String &s) {
  String o = "\"";
  for (unsigned i = 0; i < s.length(); i++) { const char c = s[i]; if ((uint8_t)c < 0x20) continue; if (c == '"' || c == '\\') o += '\\'; o += c; }
  return o += '"';
}
static String hello(const State &s) {
  uint8_t m[6]; esp_read_mac(m, ESP_MAC_WIFI_STA);
  char id[13], tag[5];
  // Without a screen the dongle with the lowest number answers to gotekomega.local. That is not for us: ours is high.
  snprintf(id, sizeof id, "FF%02X%02X%02X%02X%02X", m[1], m[2], m[3], m[4], m[5]);
  snprintf(tag, sizeof tag, "%02X%02X", m[4], m[5]);
  String disk = s.disk; if (disk.length() > 96) disk = disk.substring(0, 96);      // the screen reads 600 bytes
  auto yes = [](bool b) { return b ? "true" : "false"; };
  return String("{\"gti\":1,\"id\":\"") + id + "\",\"name\":" + text(label) + ",\"ip\":\"" + WiFi.localIP().toString() +
    "\",\"board\":\"fluxdrive\",\"fw\":" + text(version) + ",\"hd\":false,\"port\":80,\"tcp\":" + PORT + ",\"loaded\":" + yes(s.loaded) +
    ",\"disk\":" + text(disk) + ",\"amiga\":" + yes(s.amiga) + ",\"load_id\":" + s.loadId + ",\"dirty\":0,\"wp\":" + yes(s.wp) +
    ",\"stored\":true,\"tag\":\"" + tag + "\",\"lk\":0,\"lkd\":0,\"enr\":0}";
}

// Exactly n bytes, or false when they stay away.
static bool take(WiFiClient &c, uint8_t *p, size_t n, uint32_t patience = 3000) {
  for (uint32_t t = millis(); n;) {
    const int got = c.available() > 0 ? c.read(p, n > 4096 ? 4096 : n) : 0;
    if (got > 0) { p += got; n -= got; t = millis(); continue; }
    if (!c.connected() || millis() - t > patience) return false;
    delay(1);
  }
  return true;
}
static void answer(WiFiClient &c, uint8_t b) { c.write(b); }
static void little(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = v >> (8 * i); }
// Closing with bytes unread throws our answer away on the other side.
static void refuse(WiFiClient &c, uint32_t n) {
  uint8_t sink[512];
  for (uint32_t t = millis(), last = t; n && c.connected() && millis() - t < 5000 && millis() - last < 300;) {
    const int got = c.available() > 0 ? c.read(sink, n < sizeof sink ? n : sizeof sink) : 0;
    if (got > 0) { n -= got; last = millis(); } else delay(1);
  }
  answer(c, 0);
}
// A length and that many bytes; what does not fit is dropped.
static bool takeName(WiFiClient &c, String &s) {
  uint8_t n, b;
  s = "";
  if (!take(c, &n, 1)) return false;
  while (n--) { if (!take(c, &b, 1)) return false; if (b >= 0x20 && s.length() < 96) s += (char)b; }
  return true;
}
static String next;                 // the name of the disk that comes
static void push(WiFiClient &c, uint32_t size) {
  uint8_t *to = nullptr;
  if (size == DISK) for (uint32_t t = millis(); !(to = drv.reserve()) && c.connected() && millis() - t < 20000;) delay(100);
  if (!to) return refuse(c, size);
  const bool whole = take(c, to, DISK, 15000);
  String name = next.length() ? next : String("DISK"); next = "";
  if (!name.endsWith(".adf") && !name.endsWith(".ADF")) name += ".adf";
  if (!whole) { drv.release(); return answer(c, 0); }
  if (!drv.insert(name)) return answer(c, 0);
  pushes = pushes + 1;
  uint8_t r[5] = {1}; little(r + 1, drv.state().loadId);
  c.write(r, sizeof r);
}
static void command(WiFiClient &c) {
  uint8_t cmd, b[8]; String s;
  if (!take(c, &cmd, 1)) return;
  switch (cmd) {
    case 0x01: {                    // the sectors the Amiga changed: none, a disk from a screen is write protected
      const State d = drv.state();
      uint8_t r[14 + 220 + 4] = {'S', 'V', '1', 0};
      little(r + 4, d.loadId); little(r + 8, d.loaded ? DISK : 0); r[12] = 220;
      little(r + 234, esp_rom_crc32_le(0, r + 14, 220));
      c.write(r, sizeof r);
      take(c, b, 1, 10000);
      return;
    }
    case 0x02: {                    // the state
      const State d = drv.state();
      uint8_t r[21] = {'S', 'T', 1};
      little(r + 3, d.loadId); little(r + 9, 0xFFFFFFFF); little(r + 17, d.loaded ? DISK : 0);
      c.write(r, sizeof r);
      return;
    }
    case 0x03: case 0x04: drv.eject(); return answer(c, 1);
    case 0x06: { const bool ok = takeName(c, s); next = ok ? s : String(); return answer(c, ok); }
    case 0x0A: return answer(c, take(c, b, 7) && takeName(c, s));      // which screen it is: all may
    case 0x10: return answer(c, take(c, b, 1) && b[0] < 2 && drv.protect(b[0]));
    default: answer(c, 0);          // also the ones for a second drive
  }
}
static void task(void *) {
  WiFiServer server(PORT, 4); WiFiUDP udp;
  bool up = false, soon = false; uint32_t said = 0, known = 0;
  for (;;) {
    delay(20);
    const bool home = WiFi.status() == WL_CONNECTED;
    if (home != up) {
      if (home) { if (!udp.begin(FOUND)) { delay(1000); continue; } server.begin(); server.setNoDelay(true); soon = true; }
      else { udp.stop(); server.end(); }
      up = home;
    }
    if (!up) continue;
    for (int i = 0; i < 8 && udp.parsePacket() > 0; i++) {
      char b[400]; const int n = udp.read(b, sizeof b - 1); b[n > 0 ? n : 0] = 0;
      if (strstr(b, "\"gti\":1") && strstr(b, "\"role\":\"panel\"")) { heard = heard + 1; soon = true; }
    }
    if (WiFiClient c = server.available()) {
      c.setNoDelay(true);
      uint8_t h[4];
      if (take(c, h, 4)) { const uint32_t size = h[0] << 24 | h[1] << 16 | h[2] << 8 | h[3]; if (size == 0xFFFFFFFF) command(c); else push(c, size); }
      c.flush(); delay(50); c.stop();
    }
    const State s = drv.state();
    const uint32_t now = millis(), sum = s.loadId * 8 + s.loaded * 4 + s.wp * 2 + s.amiga;
    if (now - said < 1000 || !(soon || sum != known || now - said >= 12000)) continue;
    const String j = hello(s);
    IPAddress all = WiFi.localIP(); all[3] = 255;        // some access points pass on only one of the two
    for (const IPAddress &to : {all, IPAddress(255, 255, 255, 255)}) { udp.beginPacket(to, FOUND); udp.write((const uint8_t *)j.c_str(), j.length()); udp.endPacket(); }
    said = now; known = sum; soon = false;
  }
}
static void begin(const char *name, const char *fw, const Drive &d) {
  label = name; version = fw; drv = d;
  xTaskCreatePinnedToCore(task, "fleet", 6144, nullptr, 1, nullptr, 0);
}
}
