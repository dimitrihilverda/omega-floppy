// The real FloppyBridge (as in amiberry) on one end of a pty, GwDrive on the other.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include "floppybridge_abstract.h"
#include "CommonBridgeTemplate.h"
#include "GreaseWeazleBridge.h"
#include "../src/gw_drive.h"
using namespace std::chrono;
static uint32_t ms() { return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count(); }
static GwDrive drv; static std::atomic<bool> writable{false}; static std::atomic<bool> quit{false}; static std::atomic<uint8_t *> swapTo{nullptr};
static void device(int fd) {
  uint8_t b[64]; size_t n = 0, p = 0;
  while (!quit) {
    if (auto s = swapTo.exchange(nullptr)) drv.insert(s, writable);
    if (p == n) { n = drv.transmit(b, 64); p = 0; }
    pollfd f{fd, (short)(POLLIN | (n ? POLLOUT : 0)), 0};
    poll(&f, 1, 5);
    if (f.revents & POLLIN) { uint8_t r[64]; int k = read(fd, r, 64); for (int i = 0; i < k; i++) drv.receive(r[i], ms()); }
    if (n && (f.revents & POLLOUT)) { int k = write(fd, b + p, n - p); if (k > 0) p += k; }
  }
}
static bool waitFor(std::function<bool()> f, int t) { auto e = ms() + t; while (ms() < e) { if (f()) return true; usleep(1000); } return false; }
static int decode(FloppyDiskBridge *br, const uint8_t *want, int track) {   // good sectors
  const int len = br->maxMFMBitPosition(); std::vector<uint8_t> bit(len * 2);
  for (int i = 0; i < len; i++) bit[i] = bit[i + len] = br->getMFMBit(i);
  auto w32 = [&](int p) { uint32_t v = 0; for (int i = 0; i < 32; i++) v = v << 1 | bit[(p + i) % len]; return v; };
  bool ok[11] = {};
  for (int i = 0; i < len; i++) {
    if (w32(i) != 0x44894489) continue;
    int p = i + 32; auto lng = [&](int q, int gap) { return (w32(q) & 0x55555555) << 1 | (w32(q + gap) & 0x55555555); };
    uint32_t info = lng(p, 32); int s = info >> 8 & 255;
    if (info >> 24 != 255 || (int)(info >> 16 & 255) != track || s > 10) continue;
    uint32_t dsum = lng(p + 64 + 256 + 64, 32), c = 0; bool same = true; int d = p + 64 + 256 + 128;
    for (int k = 0; k < 128; k++) {
      uint32_t v = lng(d + k * 32, 4096); c ^= (v >> 1 ^ v) & 0x55555555;
      const uint8_t *q = want + (track * 11 + s) * 512 + k * 4;
      same &= v == ((uint32_t)q[0] << 24 | q[1] << 16 | q[2] << 8 | q[3]);
    }
    if (same && c == dsum) ok[s] = true;
  }
  int n = 0; for (bool o : ok) n += o; return n;
}
#define printf(...) (printf(__VA_ARGS__), fflush(stdout))
int main(int, char **av) {
  std::vector<uint8_t> A(901120), B; FILE *f = fopen(av[1], "rb"); if (!f || fread(A.data(), 1, A.size(), f) != A.size()) return 2;
  B = A; for (auto &x : B) x ^= 0x5A;
  int m, s; char name[64]; termios t; openpty(&m, &s, name, 0, 0); tcgetattr(s, &t); cfmakeraw(&t); tcsetattr(s, TCSANOW, &t);
  fcntl(m, F_SETFL, O_NONBLOCK);
  drv.insertAtBoot(A.data()); std::thread th(device, m);
  int fails = 0;
  FloppyDiskBridge &br = *new GreaseWeazleDiskBridge(FloppyBridge::BridgeMode::bmFast, FloppyBridge::BridgeDensityMode::bdmAuto, false, false, false, name, FloppyBridge::DriveSelection(1));  // too big for the stack
  if (!br.initialise()) { printf("FAIL initialise: %s\n", br.getLastErrorMessage()); _exit(1); }
  auto all = [&](const uint8_t *want, int step, const char *what) {
    br.setMotorStatus(false, true); int good = 0, n = 0; auto t0 = ms(); waitFor([&] { return br.isReady(); }, 5000);
    for (int tr = 0; tr < 160; tr += step) { n++;
      br.gotoCylinder(tr / 2, tr & 1); 
      int g = 0; waitFor([&] { if (!br.isMFMDataAvailable()) return false; g = decode(&br, want, tr); if (g < 11) { br.mfmSwitchBuffer(tr & 1); return false; } return true; }, 4000);
      if (g == 11) good++; else printf("  track %d: %d/11\n", tr, g);
    }
    printf("%s %s: %d/%d tracks, %u ms\n", good == n ? "PASS" : "FAIL", what, good, n, ms() - t0); fails += good != n;
  };
  printf("disk in drive: %d, protected: %d, HD: %d\n", waitFor([&] { return br.isDiskInDrive(); }, 5000), br.isWriteProtected(), (int)br.getDriveTypeID());
  all(A.data(), 1, "disk A");
  swapTo = B.data();
  bool gone = waitFor([&] { if (!br.isDiskInDrive()) return true; return false; }, 8000), back = false;
  if (gone) back = waitFor([&] { return br.isDiskInDrive(); }, 10000);
  printf("%s swap: removed seen %d, inserted seen %d\n", gone && back ? "PASS" : "FAIL", gone, back); fails += !(gone && back);
  all(B.data(), 7, "disk B after swap");
  // the game keeps the motor on and steps the head right through the swap
  br.setMotorStatus(true, true);
  for (int i = 0; i < 5; i++) {
    uint8_t *next = i & 1 ? B.data() : A.data();
    const auto t0 = ms(); swapTo = next; bool seen = false; int tr = 0; uint32_t okAt = 0;
    while (ms() - t0 < 15000 && !okAt) {
      br.gotoCylinder(tr / 2, tr & 1);
      const auto e = ms() + 60 + 90 * i;
      while (ms() < e) { seen |= !br.isDiskInDrive(); usleep(500); }
      if (seen && br.isDiskInDrive() && br.isReady() && waitFor([&] { return br.isMFMDataAvailable(); }, 300) && decode(&br, next, tr) == 11) okAt = ms();
      tr = (tr + 2) % 12;
    }
    printf("%s swap while reading %d: removal seen %d, new disk read after %u ms\n", okAt ? "PASS" : "FAIL", i, seen, okAt ? okAt - t0 : 0); fails += !okAt;
  }
  // ---- writing, the way the emulator does it: words into the buffer, commit, wait until complete
  auto say = [&](bool ok, const char *what) { printf("%s %s\n", ok ? "PASS" : "FAIL", what); fails += !ok; };
  auto insert = [&](std::vector<uint8_t> &d, bool w) {
    writable = w; swapTo = d.data();
    return waitFor([&] { return !br.isDiskInDrive(); }, 8000) && waitFor([&] { return br.isDiskInDrive(); }, 10000); };
  auto mfmOf = [&](const std::vector<uint8_t> &d, int tr) {      // a track as trackdisk.device makes it: a gap, 11 sectors
    std::vector<uint16_t> out(350, 0xAAAA); int last = 0;
    auto lng = [&](uint32_t v) { v &= 0x55555555; for (int i = 30; i >= 0; i -= 2) { int b = v >> i & 1, k = !b && !last; last = b;
        static uint16_t acc; static int n; acc = acc << 2 | k << 1 | b; if ((n += 2) == 16) { out.push_back(acc); n = 0; } } };
    auto two = [&](uint32_t v) { lng(v >> 1); lng(v); };
    for (int s = 0; s < 11; s++) {
      const uint8_t *q = d.data() + (tr * 11 + s) * 512; auto be = [&](int i) { return (uint32_t)q[i] << 24 | q[i+1] << 16 | q[i+2] << 8 | q[i+3]; };
      lng(0); out.push_back(0x4489); out.push_back(0x4489); last = 1;
      const uint32_t info = 0xFF000000u | tr << 16 | s << 8 | (11 - s); two(info); for (int i = 0; i < 8; i++) lng(0);
      two((info >> 1 ^ info) & 0x55555555); uint32_t c = 0; for (int i = 0; i < 512; i += 4) c ^= be(i) >> 1 ^ be(i); two(c & 0x55555555);
      for (int i = 0; i < 512; i += 4) lng(be(i) >> 1); for (int i = 0; i < 512; i += 4) lng(be(i));
    }
    return out; };
  auto writeTrack = [&](const std::vector<uint16_t> &m, int tr, int at) {
    br.gotoCylinder(tr / 2, tr & 1); br.isWriteComplete();
    for (size_t i = 0; i < m.size(); i++) br.writeShortToBuffer(tr & 1, tr / 2, m[i], at + i * 16);
    br.commitWriteBuffer(tr & 1, tr / 2);
    return waitFor([&] { return br.isWriteComplete(); }, 5000); };
  auto readBack = [&](const uint8_t *want, int tr) { br.gotoCylinder(tr / 2, tr & 1); int g = 0;
    waitFor([&] { if (!br.isMFMDataAvailable()) return false; g = decode(&br, want, tr); if (g < 11) br.mfmSwitchBuffer(tr & 1); return g == 11; }, 4000); return g; };
  std::vector<uint8_t> W = A, N = A; srand(7); for (auto &x : N) x = rand() >> 4;
  std::vector<uint8_t> P = A;
  br.setMotorStatus(false, true);
  say(insert(P, false) && br.isWriteProtected(), "protected disk is seen as protected");
  writeTrack(mfmOf(N, 10), 10, 5000); say(P == A, "a write to a protected disk changes nothing");
  { const bool in = insert(W, true); const auto t = ms(); const bool open = waitFor([&] { return !br.isWriteProtected(); }, 5000);
    printf("  swap seen %d, writable after %u ms\n", in, ms() - t); say(in && open, "writable disk is seen as writable"); }
  waitFor([&] { return br.isReady(); }, 5000);
  int good = 0, n = 0; std::vector<uint8_t> want = A; auto w0 = ms();
  for (int tr : {0, 1, 2, 33, 79, 80, 81, 100, 127, 158, 159}) {              // both sides, below and above cylinder 40 (precompensation)
    n++; const bool done = writeTrack(mfmOf(N, tr), tr, tr % 3 ? 5000 : 0);
    memcpy(&want[tr * 5632], &N[tr * 5632], 5632);
    const bool image = W == want; const int g = readBack(N.data(), tr);
    if (done && image && g == 11) good++; else printf("  track %d: complete %d, image %d, read back %d/11\n", tr, done, image, g);
  }
  printf("%d of %d tracks written and read back, %u ms\n", good, n, ms() - w0); fails += good != n;
  { auto m = mfmOf(N, 20); m[350 + 544 * 3 + 200] ^= 0x0010; m[350 + 544 * 3 + 200] |= 0; writeTrack(m, 20, 0);
    std::vector<uint8_t> x = want; memcpy(&x[20 * 5632], &N[20 * 5632], 5632); memcpy(&x[(20 * 11 + 3) * 512], &want[(20 * 11 + 3) * 512], 512);
    say(W == x, "a damaged sector is not kept, its neighbours are"); want = W; }
  { writeTrack(mfmOf(N, 30), 40, 0); say(W == want, "sectors of another track are not kept"); }
  { const uint32_t o = drv.stats.odd; std::vector<uint16_t> m(6000, 0x5245); writeTrack(m, 50, 0); say(W == want && drv.stats.odd > o, "a track in a format of its own is counted, nothing kept"); }
  say(readBack(want.data(), 60) == 11, "reading still works after that");
  printf("writes %u, sectors %u, refused %u, other format %u\n", drv.stats.writes, drv.stats.sectors, drv.stats.badSectors, drv.stats.odd);
  printf("commands %u, reads %u, bad %u, resyncs %u\n", drv.stats.cmds, drv.stats.reads, drv.stats.badCmds, drv.stats.resyncs);
  br.shutdown(); quit = true; th.join(); printf(fails ? "FAILED\n" : "ALL PASS\n"); _exit(fails != 0);
}
