// g++ -std=c++17 -o /tmp/t test/propfind_test.cpp && /tmp/t
#include <cstdio>
#include <vector>
#include "../src/propfind.h"
static int bad = 0;
static void check(const char *what, const std::string &folder, const std::string &xml, const std::string &want) {
  for (size_t step : {size_t(1), size_t(7), xml.size()}) {
    std::string got;
    Propfind p(folder, [&](const Propfind::Item &i) { got += i.name + (i.dir ? "/" : ":" + std::to_string(i.size)) + "|"; });
    for (size_t i = 0; i < xml.size(); i += step) p.feed(xml.data() + i, std::min(step, xml.size() - i));
    if (got != want) { printf("FAIL %s (pieces of %zu): %s\n", what, step, got.c_str()); bad++; return; }
  }
  printf("PASS %s\n", what);
}
static std::string dir(std::string h) { return "<D:response><D:href>" + h + "</D:href><D:propstat><D:prop><D:resourcetype><D:collection/></D:resourcetype></D:prop></D:propstat></D:response>"; }
static std::string file(std::string h, int n) { return "<D:response><D:href>" + h + "</D:href><D:propstat><D:prop><D:resourcetype/><D:getcontentlength>" + std::to_string(n) + "</D:getcontentlength></D:prop></D:propstat></D:response>"; }
int main() {
  const std::string a = "<?xml version=\"1.0\"?>\n<D:multistatus xmlns:D=\"DAV:\">\n", z = "</D:multistatus>";
  check("folder itself left out", "/dav/games", a + dir("/dav/games/") + dir("/dav/games/Lemmings/") + file("/dav/games/a.adf", 901120) + z, "Lemmings/|a.adf:901120|");
  check("encoded names", "/g/Pinball Dreams", a + dir("/g/Pinball%20Dreams/") + file("/g/Pinball%20Dreams/Pinball%20Dreams-2.adf", 901120) + file("/g/Pinball%20Dreams/R%26B%20%C3%A9.txt", 5) + file("/g/Pinball%20Dreams/A&amp;B.adf", 7) + z, "Pinball Dreams-2.adf:901120|R&B \xC3\xA9.txt:5|A&B.adf:7|");
  check("whole addresses", "/g", a + dir("https://nas.example:5006/g/") + file("https://nas.example:5006/g/x.adf", 3) + z, "x.adf:3|");
  check("proxy: another path for the folder", "/pub/games", a + dir("/internal/games/") + dir("/internal/games/games/") + z, "games/|");
  check("no prefix, attributes, space", "/", "<multistatus xmlns=\"DAV:\"><response><href>\n /</href><resourcetype><collection /></resourcetype></response><response a=\"1\"><href> /Turrican</href><resourcetype><collection xmlns=\"DAV:\"/></resourcetype></response></multistatus>", "Turrican/|");
  check("empty folder", "/g", a + dir("/g/") + z, "");
  if (percentDecode(percentEncode("/a b/#1 100%/\xC3\xA9")) != "/a b/#1 100%/\xC3\xA9" || percentEncode("/a b") != "/a%20b") { puts("FAIL encode"); bad++; }
  puts(bad ? "FAILED" : "ALL PASS"); return bad;
}
