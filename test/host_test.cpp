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
static GwDrive drv; static std::atomic<bool> quit{false}; static std::atomic<const uint8_t *> swapTo{nullptr};
static void device(int fd) {
  uint8_t b[64]; size_t n = 0, p = 0;
  while (!quit) {
    if (auto s = swapTo.exchange(nullptr)) drv.insert(s, ms());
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
    const uint8_t *next = i & 1 ? B.data() : A.data();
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
  printf("commands %u, reads %u, bad %u, resyncs %u\n", drv.stats.cmds, drv.stats.reads, drv.stats.badCmds, drv.stats.resyncs);
  br.shutdown(); quit = true; th.join(); printf(fails ? "FAILED\n" : "ALL PASS\n"); _exit(fails != 0);
}
