// The NAS over WebDAV: list a folder, fetch a file. Used by one task only.
#pragma once
#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <functional>
#include "propfind.h"

struct NasServer { String host, user, pass, folder; uint16_t port; bool https; };

class Nas {
public:
  using Data = std::function<bool(const uint8_t *, size_t)>;       // false stops the transfer
  String error;                                                   // why the last call failed

  bool list(const NasServer &s, const String &path, std::function<void(const Propfind::Item &)> found) {
    static const char ask[] = "<?xml version=\"1.0\"?><propfind xmlns=\"DAV:\"><prop><resourcetype/><getcontentlength/></prop></propfind>";
    const std::string full = fullPath(s, path);
    Propfind reader(full, found);
    const int code = request(s, full + (full.back() == '/' ? "" : "/"), [&] {
      http.addHeader("Depth", "1");
      http.addHeader("Content-Type", "application/xml");
      return http.sendRequest("PROPFIND", (uint8_t *)ask, sizeof ask - 1);
    });
    return finish(code, 207, [&](const uint8_t *d, size_t n) { reader.feed((const char *)d, n); return true; });
  }
  // size: what the file must be, or 0 for any
  bool get(const NasServer &s, const String &path, uint32_t size, Data data) {
    const int code = request(s, fullPath(s, path), [&] { return http.GET(); });
    if (code == 200 && size && http.getSize() >= 0 && (uint32_t)http.getSize() != size) { drop(); error = "wrong size"; return false; }
    return finish(code, 200, data);
  }
  void idle() { if (inUse && millis() - lastUse > 10000) drop(); }  // do not keep the server waiting for ever

private:
  WiFiClient plain; WiFiClientSecure secure; HTTPClient http;
  String server; bool inUse = false, kept = false; uint32_t lastUse = 0;

  struct Sink : Stream {                                           // what HTTPClient writes the body to
    Data &data; bool stopped = false;
    explicit Sink(Data &d) : data(d) {}
    size_t write(const uint8_t *p, size_t n) override { if (!stopped && data(p, n)) return n; stopped = true; return 0; }
    size_t write(uint8_t c) override { return write(&c, 1); }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
  };
  static std::string fullPath(const NasServer &s, const String &path) {
    std::string f = s.folder.c_str();
    while (!f.empty() && f.back() == '/') f.pop_back();
    return f + path.c_str();
  }
  void drop() { http.end(); plain.stop(); secure.stop(); inUse = false; }
  void open(const NasServer &s, const std::string &path) {
    const String now = s.host + ':' + s.port + (s.https ? 's' : 'p') + s.user;
    if (now != server) { drop(); server = now; }
    kept = inUse;
    secure.setInsecure();                                          // a NAS at home seldom has a certificate to check
    secure.setHandshakeTimeout(10);
    http.setReuse(true);                                           // the next file goes over the same connection
    http.setConnectTimeout(5000);
    http.setTimeout(8000);
    http.begin(s.https ? secure : plain, s.host, s.port, percentEncode(path).c_str(), s.https);
    if (s.user.length()) http.setAuthorization(s.user.c_str(), s.pass.c_str());
    inUse = true; error = "";
  }
  // The server may have closed a connection that was kept open; that only shows when it is used. Then once more, on a new one.
  int request(const NasServer &s, const std::string &path, std::function<int()> send) {
    open(s, path);
    const bool reused = kept;
    int code = send();
    if (code < 0 && code != HTTPC_ERROR_READ_TIMEOUT && reused) { drop(); open(s, path); code = send(); }
    return code;
  }
  bool finish(int code, int wanted, Data data) {
    bool ok = false;
    if (code == wanted) {
      Sink sink(data);
      const int n = http.writeToStream(&sink);
      ok = n >= 0 && !sink.stopped;
      if (!ok) error = sink.stopped ? String("wrong size") : "the transfer broke off (" + HTTPClient::errorToString(n) + ")";
    } else if (code == 401 || code == 403) error = "the NAS refuses the user name or password";
    else if (code == 404) error = "not found on the NAS";
    else if (code < 0) error = "no answer from the NAS (" + HTTPClient::errorToString(code) + ")";
    else error = "the NAS answers with code " + String(code);
    if (ok) http.end(); else drop();
    lastUse = millis();
    return ok;
  }
};
