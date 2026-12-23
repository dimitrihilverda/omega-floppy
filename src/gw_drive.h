// Emulated Greaseweazle with one Amiga DD drive holding an ADF. Portable C++:
// no Arduino calls, so test/ can run it on a PC against the real FloppyBridge.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

class GwDrive {
public:
  static const uint32_t ADF_SIZE = 901120;
  static const uint32_t SAMPLE_HZ = 24000000;     // makes every DD flux gap one byte
  static const uint32_t SWAP_MS = 1000;           // how long the host sees "no disk" at a swap, from when it looked
  static const uint32_t TRACK_BYTES = 12500;      // 200 ms at 2 us per MFM cell

  struct Stats { uint32_t cmds, reads, badCmds, resyncs, streamed; } stats = {};
  uint8_t cyl = 0, head = 0, lastCmd = 255;
  bool motor = false;

  // A swap is "no disk" until the host has looked, and SWAP_MS longer: a host that only
  // steps the head meanwhile would otherwise go on with its cache of the old disk.
  void insert(const uint8_t *adf, uint32_t) {
    if (disk) { changed = true; seen = false; }   // into an empty drive the host knows of: straight in
    disk = adf; built = -1;
  }
  void insertAtBoot(const uint8_t *adf) { disk = adf; built = -1; changed = false; }
  void eject() { if (disk) seen = false; disk = nullptr; built = -1; changed = true; }
  bool present(uint32_t nowMs) const { return disk && (!changed || (seen && nowMs - seenAt >= SWAP_MS)); }

  void resetComms() { inLen = 0; outLen = outPos = 0; streaming = false; }

  bool reading() const { return streaming; }

  // One byte from the host.
  void receive(uint8_t b, uint32_t nowMs) {
    if (inLen && nowMs - lastRx > 500) { inLen = 0; stats.resyncs++; }
    lastRx = nowMs;
    in[inLen++] = b;
    if (inLen < 2) return;
    if (in[1] < 2 || in[1] > sizeof in) { reply(in[0], BadCommand); inLen = 0; return; }
    if (inLen == in[1]) { command(nowMs); inLen = 0; }
  }

  // Bytes for the host; 0 when there is nothing to send.
  size_t transmit(uint8_t *out, size_t max) {
    size_t n = 0;
    while (n < max) {
      if (outPos < outLen) { out[n++] = outBuf[outPos++]; continue; }
      outPos = outLen = 0;
      if (!streaming) break;
      nextFlux();
    }
    stats.streamed += n;
    return n;
  }

private:
  enum { Okay = 0, BadCommand = 1, NoIndex = 2, Wrprot = 6, BadPin = 10, BadCylinder = 11 };
  const uint8_t *disk = nullptr;
  uint32_t seenAt = 0, lastRx = 0;
  bool changed = true, seen = false, streaming = false;
  uint8_t in[64], outBuf[64], fluxStatus = Okay;
  size_t inLen = 0, outLen = 0, outPos = 0;
  uint8_t delays[10] = {10, 0, 0xB8, 0x0B, 15, 0, 0xEE, 2, 0x10, 0x27};
  uint8_t mfm[TRACK_BYTES];
  int built = -1;
  // flux stream
  uint32_t cell = 0, gap = 0, ticks = 0, tickLimit = 0, linger = 0;
  uint16_t indexLeft = 0;

  void put(uint8_t b) { if (outLen < sizeof outBuf) outBuf[outLen++] = b; }
  void reply(uint8_t cmd, uint8_t ack) { lastCmd = cmd; put(cmd); put(ack); if (ack == BadCommand) stats.badCmds++; }
  static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

  void settle(uint32_t now) { if (present(now)) changed = false; }
  void look(uint32_t now) { if (changed && !seen) { seen = true; seenAt = now; } }

  void command(uint32_t now) {
    const uint8_t c = in[0], *a = in + 2, n = in[1] - 2;
    stats.cmds++;
    outLen = outPos = 0; streaming = false;
    switch (c) {
      case 0: {                                   // GetInfo
        if (n < 1 || a[0] > 1) return reply(c, BadCommand);
        uint8_t r[32] = {0};
        if (a[0] == 0) {
          r[0] = 1; r[1] = 5; r[2] = 1; r[3] = 22;  // firmware 1.5, main, max command
          for (int i = 0; i < 4; i++) r[4 + i] = SAMPLE_HZ >> (8 * i);
          r[8] = 4; r[9] = 1;                       // V4.1, full speed USB
        }
        reply(c, Okay);
        for (uint8_t b : r) put(b);
        return;
      }
      case 2:                                     // Seek
        if (n < 1 || a[0] > 83) return reply(c, BadCylinder);
        cyl = a[0]; settle(now); return reply(c, Okay);
      case 22: settle(now); return reply(c, Okay); // NoClickStep
      case 3: head = n && a[0]; return reply(c, Okay);
      case 4:                                     // SetParams
        if (n < 1 || a[0] != 0) return reply(c, BadCommand);
        memcpy(delays, a + 1, n - 1 > 10 ? 10 : n - 1); return reply(c, Okay);
      case 5: {                                   // GetParams
        if (n < 2 || a[0] != 0 || a[1] > 32) return reply(c, BadCommand);
        const uint8_t want = a[1];
        reply(c, Okay);
        for (uint8_t i = 0; i < want; i++) put(i < 10 ? delays[i] : 0);
        return;
      }
      case 6: motor = n > 1 && a[1]; return reply(c, Okay);
      case 7: return startRead(now, a, n);
      case 8: case 17: fluxStatus = Wrprot; return reply(c, Wrprot);
      case 9: return reply(c, fluxStatus);
      case 12: case 13: case 14: case 15: return reply(c, Okay);
      case 16: motor = false; return reply(c, Okay);
      case 20: {                                  // GetPin
        uint8_t v;
        if (n < 1) return reply(c, BadCommand);
        if (a[0] == 28) v = 0;                    // write protected
        else if (a[0] == 34) { v = present(now) && !changed; look(now); }
        else if (a[0] == 26) v = cyl != 0;
        else return reply(c, BadPin);
        reply(c, Okay); put(v); return;
      }
      default: return reply(c, BadCommand);
    }
  }

  void startRead(uint32_t now, const uint8_t *a, uint8_t n) {
    if (n < 6) return reply(7, BadCommand);
    stats.reads++;
    tickLimit = le32(a);
    indexLeft = a[4] | a[5] << 8;
    linger = n >= 10 ? le32(a + 6) : SAMPLE_HZ / 2000;
    reply(7, Okay);
    if (!present(now)) { look(now); fluxStatus = NoIndex; put(0); return; }
    fluxStatus = Okay;
    buildTrack();
    cell = TRACK_BYTES * 8 - 2000;                // the index comes by almost at once
    gap = ticks = 0;
    streaming = true;
  }

  void nextFlux() {
    const uint32_t cells = TRACK_BYTES * 8, perCell = SAMPLE_HZ / 500000;
    for (;;) {
      if (cell == cells) {
        cell = 0;
        const uint32_t t = gap * perCell;
        put(255); put(1);
        put(1 | t << 1); put(1 | t >> 6); put(1 | t >> 13); put(1 | t >> 20);
        if (indexLeft && --indexLeft == 0) tickLimit = ticks + linger;
      }
      const bool one = mfm[cell >> 3] >> (7 - (cell & 7)) & 1;
      cell++; gap++; ticks += perCell;
      if (one) { put(gap * perCell); gap = 0; break; }  // 96, 144 or 192: always < 250
    }
    if (tickLimit && ticks >= tickLimit) { put(0); streaming = false; }
  }

  // ---- ADF track -> MFM ------------------------------------------------------
  uint8_t *w; uint8_t lastBit;
  void cells32(uint32_t data) {                   // data bits sit in 0x55555555
    data &= 0x55555555;
    const uint32_t inv = ~data & 0x55555555;
    uint32_t clk = (inv << 1) & (inv >> 1 | (lastBit ? 0 : 0x80000000u));
    data |= clk;
    lastBit = data & 1;
    *w++ = data >> 24; *w++ = data >> 16; *w++ = data >> 8; *w++ = data;
  }
  static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

  void buildTrack() {
    const int track = (cyl > 79 ? 79 : cyl) * 2 + head;
    if (track == built) return;
    built = track;
    w = mfm; lastBit = 0;
    const uint8_t *src = disk + track * 11 * 512;
    for (int s = 0; s < 11; s++, src += 512) {
      cells32(0);
      *w++ = 0x44; *w++ = 0x89; *w++ = 0x44; *w++ = 0x89; lastBit = 1;
      const uint32_t info = 0xFF000000u | track << 16 | s << 8 | (11 - s);
      uint32_t sum = (info >> 1 ^ info) & 0x55555555;
      cells32(info >> 1); cells32(info);
      for (int i = 0; i < 8; i++) cells32(0);     // sector label
      cells32(sum >> 1); cells32(sum);
      sum = 0;
      for (int i = 0; i < 512; i += 4) { const uint32_t v = be32(src + i); sum ^= v >> 1 ^ v; }
      sum &= 0x55555555;
      cells32(sum >> 1); cells32(sum);
      for (int i = 0; i < 512; i += 4) cells32(be32(src + i) >> 1);
      for (int i = 0; i < 512; i += 4) cells32(be32(src + i));
    }
    while (w < mfm + TRACK_BYTES) cells32(0);     // the gap before the index
  }
};
