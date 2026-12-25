// A folder of the NAS as a second USB stick, next to the drive on the same plug: TheA1200 shows it as a disk that can
// only be read. fat_view.h works out the sectors, this is the USB side and the memory between the two.
// Everything that waits for the NAS happens in our own task, never in TinyUSB's: the drive on DF0 goes on meanwhile.
// (The core's own mass storage makes the host's question wait inside TinyUSB's task, and the drive with it.)
#pragma once
#include "tusb.h"
#include "device/usbd_pvt.h"
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_rom_crc.h>
#include "fat_view.h"

// The list of files is in flash, at the end of the half for the firmware that is not running: an update does not get
// that far. So the disk is there at once when TheA1200 starts, before the Wi-Fi is.
class DiskList {
  static constexpr uint32_t MAGIC = 0x3253494C, PAGE = 4096;      // another number when the list has to be made anew after an update
  struct Head { uint32_t magic, seq, server, len, crc; };
  uint32_t seq = 0; Head now{};
  static bool good(const Head &h) { return h.magic == MAGIC && h.len <= ROOM; }
public:
  static constexpr uint32_t ROOM = 384 * 1024;      // some 9000 files; leaves 1.5 MB of the half for the firmware
  const uint8_t *data = nullptr;    // the newest one
  const char *why = "no list";      // there is none
  uint32_t crc() const { return now.crc; }
  uint32_t server() const { return now.server; }
  bool mine = false;                // there is one for this folder
  // The newest list of this folder. Each half may hold one; the numbers go on from the highest of the two.
  void begin(uint32_t server) {
    const esp_partition_t *halves[] = {esp_ota_get_running_partition(), esp_ota_get_next_update_partition(nullptr)}, *best = nullptr;
    for (auto p : halves) {
      Head h;
      if (!p || esp_partition_read(p, p->size - ROOM - PAGE, &h, sizeof h) != ESP_OK || !good(h)) continue;
      if (h.seq > seq) seq = h.seq;
      if (h.server == server && (!best || h.seq > now.seq)) { now = h; best = p; }
    }
    if (!best) return;
    mine = true;
    spi_flash_mmap_handle_t handle; const void *at;
    if (esp_partition_mmap(best, best->size - ROOM, now.len, SPI_FLASH_MMAP_DATA, &at, &handle) != ESP_OK) { why = "the list could not be opened"; return; }
    if (esp_rom_crc32_le(0, (const uint8_t *)at, now.len) == now.crc) data = (const uint8_t *)at; else why = "the list is damaged";
  }
  bool write(uint32_t server, const uint8_t *d, uint32_t len) {      // is seen after a restart
    const esp_partition_t *p = esp_ota_get_next_update_partition(nullptr);
    if (!p || len > ROOM) return false;
    data = nullptr;                  // it may be there that we write
    const uint32_t at = p->size - ROOM;
    for (uint32_t a = at - PAGE; a < at + len; a += PAGE) { if (esp_partition_erase_range(p, a, PAGE) != ESP_OK) return false; delay(5); }
    for (uint32_t a = 0; a < len; a += PAGE) { if (esp_partition_write(p, at + a, d + a, len - a < PAGE ? len - a : PAGE) != ESP_OK) return false; delay(1); }
    const Head h = {MAGIC, ++seq, server, len, esp_rom_crc32_le(0, d, len)};
    uint8_t back[256]; uint32_t crc = 0;
    for (uint32_t a = 0; a < len; a += sizeof back) {
      const uint32_t n = len - a < sizeof back ? len - a : sizeof back;
      if (esp_partition_read(p, at + a, back, n) != ESP_OK) return false;
      crc = esp_rom_crc32_le(crc, back, n);
    }
    return crc == h.crc && esp_partition_write(p, at - PAGE, &h, sizeof h) == ESP_OK;
  }
};

namespace NetDisk {
static constexpr uint8_t OUT = 0x02, IN = 0x82;      // DF1's: the chip has no room for both
static FatView view;
static volatile bool present = false;               // there is a disk in it, for the host
static volatile uint32_t commands = 0, blocks = 0, failures = 0;
static volatile uint32_t waitNas = 0, waitHost = 0, refused = 0;    // longest wait in ms for a piece of a file, for the host; transfers USB did not take
static void longest(volatile uint32_t &w, uint32_t since) { const uint32_t t = millis() - since; if (t > w) w = t; }

// ---- pieces of files: 32 KB, a cluster --------------------------------------------------
struct Piece { enum S : uint8_t { FREE, WANTED, READY, FAILED }; volatile S state = FREE; uint32_t entry = 0, n = 0, asked = 0; uint8_t *mem = nullptr; };
static Piece piece[2];
static SemaphoreHandle_t pieces, arrived;            // the lock of those two; one of them has come
static void (*wake)();                               // there is something to fetch
static uint32_t turn = 0;
static Piece *find(uint32_t entry, uint32_t n) { for (Piece &p : piece) if (p.state != Piece::FREE && p.entry == entry && p.n == n) return &p; return nullptr; }
static bool want(uint32_t entry, uint32_t n) {       // false: both are still on their way
  bool fresh = false;
  xSemaphoreTake(pieces, portMAX_DELAY);
  Piece *p = find(entry, n);
  if (!p) {
    for (Piece &q : piece) if (q.state != Piece::WANTED && (!p || q.asked < p->asked)) p = &q;
    if (p) { p->entry = entry; p->n = n; p->state = Piece::WANTED; fresh = true; }
  }
  if (p) p->asked = ++turn;
  xSemaphoreGive(pieces);
  if (fresh) wake();
  return p;
}
// Bytes of a file, from the NAS or from memory. False: it is not coming.
static bool bytes(const FatView::Part &part, uint8_t *to) {
  const uint32_t n = part.offset / FatView::CLUSTER, from = millis();
  bool again = false;
  for (;;) {
    const bool there = want(part.entry, n);
    xSemaphoreTake(pieces, portMAX_DELAY);
    Piece *p = there ? find(part.entry, n) : nullptr;
    const Piece::S s = p ? p->state : Piece::WANTED;
    if (s == Piece::READY) memcpy(to, p->mem + part.offset % FatView::CLUSTER, part.bytes);
    if (s == Piece::FAILED) p->state = Piece::FREE;
    xSemaphoreGive(pieces);
    if (s != Piece::WANTED) longest(waitNas, from);
    if (s == Piece::READY) {        // and have the next one on its way
      if ((n + 1) * FatView::CLUSTER < view.at(part.entry).size && part.offset % FatView::CLUSTER == 0) want(part.entry, n + 1);
      return true;
    }
    if (s == Piece::FAILED) { if (again) return false; again = true; }
    if (millis() - from > 20000) { longest(waitNas, from); return false; }       // Linux gives us 30 s
    if (s == Piece::WANTED) xSemaphoreTake(arrived, pdMS_TO_TICKS(200));
  }
}
// For the task of the NAS: fetches what is wanted, longest waiting first.
template <class Get> static void serve(Get get) {
  for (;;) {
    xSemaphoreTake(pieces, portMAX_DELAY);
    Piece *p = nullptr;
    for (Piece &q : piece) if (q.state == Piece::WANTED && (!p || q.asked < p->asked)) p = &q;
    xSemaphoreGive(pieces);
    if (!p) return;
    const uint32_t size = view.at(p->entry).size, from = p->n * FatView::CLUSTER, left = size - from;
    const bool ok = get(p->entry, size, from, left < FatView::CLUSTER ? left : FatView::CLUSTER, p->mem);
    if (!ok) failures = failures + 1;
    xSemaphoreTake(pieces, portMAX_DELAY);
    p->state = ok ? Piece::READY : Piece::FAILED;
    xSemaphoreGive(pieces);
    xSemaphoreGive(arrived);
  }
}

// ---- USB ------------------------------------------------------------------------------
static uint8_t first = 0xFF;
static volatile bool up = false; static volatile uint32_t life = 0;       // every start of the bus is another life
static SemaphoreHandle_t outDone, inDone; static volatile uint32_t outBytes = 0;
struct Transfer { uint8_t ep; uint8_t *p; uint16_t n; uint32_t life; };
static Transfer todo[2];
static void reset(uint8_t) { up = false; life = life + 1; }
static uint16_t open(uint8_t port, tusb_desc_interface_t const *d, uint16_t max) {
  if (d->bInterfaceNumber != first || d->bInterfaceClass != TUSB_CLASS_MSC) return 0;
  const uint8_t *p = tu_desc_next(d);
  for (int i = 0; i < 2; i++, p = tu_desc_next(p)) if (!usbd_edpt_open(port, (tusb_desc_endpoint_t const *)p)) return 0;
  life = life + 1; up = true;
  return p - (const uint8_t *)d;
}
static bool control(uint8_t port, uint8_t stage, tusb_control_request_t const *r) {
  if (r->bmRequestType_bit.type != TUSB_REQ_TYPE_CLASS || r->wIndex != first) return false;
  static uint8_t none = 0;
  if (r->bRequest == 0xFE) return stage != CONTROL_STAGE_SETUP || tud_control_xfer(port, r, &none, 1);     // one disk
  if (r->bRequest == 0xFF) return stage != CONTROL_STAGE_SETUP || tud_control_status(port, r);
  return false;
}
static bool done(uint8_t, uint8_t ep, xfer_result_t, uint32_t n) {
  if (ep == OUT) { outBytes = n; xSemaphoreGive(outDone); } else if (ep == IN) xSemaphoreGive(inDone);
  return true;
}
static void nothing() {}
static usbd_class_driver_t driver() {
  usbd_class_driver_t d = {};
  d.init = nothing; d.reset = reset; d.open = open; d.control_xfer_cb = control; d.xfer_cb = done;
  return d;
}
static uint16_t descriptor(uint8_t *dst, uint8_t *itf) {
  first = *itf;
  const uint8_t d[TUD_MSC_DESC_LEN] = {TUD_MSC_DESCRIPTOR(*itf, tinyusb_add_string_descriptor("OMEGA NAS"), OUT, IN, 64)};
  *itf += 1;
  memcpy(dst, d, sizeof d);
  return sizeof d;
}
static volatile uint32_t again = 0;                  // transfers that had to be started a second time
#ifdef NETDISK_TEST
static volatile bool lose = false, heal = true;      // forget one transfer; start it again when that happens
#endif
static void submit(Transfer &t) {
  usbd_defer_func([](void *a) {
    const Transfer &t = *(Transfer *)a;
#ifdef NETDISK_TEST
    if (lose && t.ep == IN && t.n >= 512) { lose = false; return; }
#endif
    if (up && t.life == life && !usbd_edpt_xfer(0, t.ep, t.p, t.n)) refused = refused + 1;
  }, &t, false);
}
static void start(uint8_t ep, uint8_t *p, uint16_t n) {
  Transfer &t = todo[ep == IN];
  xSemaphoreTake(ep == IN ? inDone : outDone, 0);
  t = {ep, p, n, life};
  submit(t);
}
static bool finished(uint8_t ep) {                   // false: the bus has started anew
  Transfer &t = todo[ep == IN];
  const SemaphoreHandle_t ready = ep == IN ? inDone : outDone;
  const uint32_t from = millis();
  uint32_t tried = from;
  while (!xSemaphoreTake(ready, pdMS_TO_TICKS(50))) {
    if (t.life != life) { if (ep == IN) longest(waitHost, from); return false; }
    // USB never got it: without this the host waits, and then resets the drive's port as well
    if (millis() - tried < 1000 || usbd_edpt_busy(0, ep)) continue;
#ifdef NETDISK_TEST
    if (!heal) continue;
#endif
    if (xSemaphoreTake(ready, pdMS_TO_TICKS(50))) break;       // it was done just now
    if (t.life == life) { again = again + 1; tried = millis(); submit(t); }
  }
  if (ep == IN) longest(waitHost, from);
  return t.life == life;
}
static bool transfer(uint8_t ep, uint8_t *p, uint16_t n) { start(ep, p, n); return finished(ep); }

// ---- the disk's commands ----------------------------------------------------------------
static constexpr uint32_t CHUNK = 4096;
static uint8_t *buf[2];
static uint8_t sense[3] = {};                        // why the last command failed
static bool fail(uint8_t key, uint8_t code, uint8_t more = 0) { sense[0] = key; sense[1] = code; sense[2] = more; return false; }
static uint32_t big(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void putBig(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static bool alive;
// Read: two buffers, one on its way to the host while the other fills.
static bool read(uint32_t lba, uint32_t count, uint32_t &sent) {
  if (lba >= view.sectors() || count > view.sectors() - lba) return fail(5, 0x21);
  bool busy = false, ok = true;
  for (int b = 0; count && ok; b ^= 1) {
    const uint32_t n = count < CHUNK / 512 ? count : CHUNK / 512;
    for (uint32_t i = 0; i < n && ok; i++) {
      FatView::Part part;
      uint8_t *to = buf[b] + i * 512;
      if (!view.sector(lba + i, to, part)) ok = present && bytes(part, to);
    }
    if (busy && !finished(IN)) { alive = false; return false; }
    busy = false;
    if (!ok) break;
    start(IN, buf[b], n * 512); busy = true;
    sent += n * 512; lba += n; count -= n; blocks = blocks + n;
  }
  if (busy && !finished(IN)) { alive = false; return false; }
  return ok || fail(3, 0x11);
}
static bool answer(const uint8_t *cmd, uint32_t want, uint32_t &sent) {       // to a command that brings something
  uint8_t *o = buf[0]; uint32_t n = 0;
  memset(o, 0, 64);
  switch (cmd[0]) {
    case 0x12:                       // inquiry
      if (cmd[1] & 1) return fail(5, 0x24);
      o[1] = 0x80; o[2] = 4; o[3] = 2; o[4] = 31; memcpy(o + 8, "OMEGA   NAS disk        1.0 ", 28); n = 36; break;
    case 0x03: o[0] = 0x70; o[2] = sense[0]; o[7] = 10; o[12] = sense[1]; o[13] = sense[2]; n = 18; fail(0, 0); break;
    case 0x1A: o[0] = 3; o[2] = 0x80; n = 4; break;             // write protected
    case 0x5A: o[1] = 6; o[3] = 0x80; n = 8; break;
    case 0x23: if (!present) return fail(2, 0x3A); o[3] = 8; putBig(o + 4, view.sectors()); o[8] = 2; o[10] = 2; n = 12; break;
    case 0x25: if (!present) return fail(2, 0x3A); putBig(o, view.sectors() - 1); putBig(o + 4, 512); n = 8; break;
    case 0x28:
      if (!present) return fail(2, 0x3A);
      if ((uint32_t)(cmd[7] << 8 | cmd[8]) * 512 != want) return fail(5, 0x24);
      return read(big(cmd + 2), cmd[7] << 8 | cmd[8], sent);
    default: return fail(5, 0x20);
  }
  sent = n < want ? n : want;
  if (sent && !transfer(IN, o, sent)) alive = false;
  return true;
}
static void task(void *) {
  static uint8_t cbw[64], csw[16];
  for (;;) {
    if (!up) { delay(5); continue; }
    if (!transfer(OUT, cbw, sizeof cbw)) continue;
    if (outBytes != 31 || memcmp(cbw, "USBC", 4)) continue;
    commands = commands + 1;
    alive = true;
    const uint8_t *cmd = cbw + 15;
    const uint32_t want = cbw[8] | cbw[9] << 8 | cbw[10] << 16 | (uint32_t)cbw[11] << 24;
    uint32_t sent = 0; bool ok;
    if (!want) switch (cmd[0]) {
      case 0x00: ok = present || fail(2, 0x3A); break;
      case 0x1B: if ((cmd[4] & 3) == 2) present = false; ok = true; break;      // ejected: until the next start
      case 0x1E: case 0x2F: case 0x35: ok = true; break;
      default: ok = fail(5, 0x20);
    }
    else if (cbw[12] & 0x80) {
      ok = answer(cmd, want, sent);
      // less than the host waits for: a packet that is not full says so
      if (alive && sent < want && sent % 64 == 0 && !transfer(IN, buf[0], 0)) alive = false;
    } else {                         // something to write: take it, and say no
      for (uint32_t left = want; alive && left;) { if (!transfer(OUT, buf[0], left < CHUNK ? left : CHUNK) || !outBytes) alive = false; else left -= outBytes < left ? outBytes : left; }
      sent = want; ok = fail(7, 0x27);
    }
    if (!alive) continue;
    memcpy(csw, "USBS", 4); memcpy(csw + 4, cbw + 4, 4);
    const uint32_t rest = want - sent; memcpy(csw + 8, &rest, 4);
    csw[12] = !ok;
    transfer(IN, csw, 13);
  }
}
static usbd_class_driver_t ours;
static bool on = false;              // set at the start
// The memory, before anything else takes it. False: not enough.
static bool memory() {
  for (auto &b : buf) if (!(b = (uint8_t *)heap_caps_malloc(CHUNK, MALLOC_CAP_INTERNAL))) return false;
  for (Piece &p : piece) if (!(p.mem = (uint8_t *)ps_malloc(FatView::CLUSTER))) return false;
  pieces = xSemaphoreCreateMutex(); arrived = xSemaphoreCreateBinary(); outDone = xSemaphoreCreateBinary(); inDone = xSemaphoreCreateBinary();
  return true;
}
static void begin(void (*fetch)()) {
  wake = fetch; ours = driver();
  xTaskCreatePinnedToCore(task, "disk", 5120, nullptr, 2, nullptr, 0);
  tinyusb_enable_interface(USB_INTERFACE_CUSTOM, TUD_MSC_DESC_LEN, descriptor);
  on = true;
}
}
