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
  // Part of a file of `size` bytes, over the connection of the part before.
  bool part(const NasServer &s, const String &path, uint32_t size, uint32_t from, uint32_t n, uint8_t *to) {
    size_t len = 0;
    const int code = request(s, fullPath(s, path), [&] {
      static const char *wanted[] = {"Content-Range"};
      http.collectHeaders(wanted, 1);
      http.addHeader("Range", "bytes=" + String(from) + "-" + String(from + n - 1));
      return http.GET();
    });
    if (code == 200) { drop(); last = code; error = "this NAS does not send parts of files"; return false; }
    if (code == 206 && !http.header("Content-Range").endsWith("/" + String(size))) { drop(); last = code; error = "a file on the NAS has changed: refresh the disk"; return false; }
    return finish(code, 206, [&](const uint8_t *d, size_t k) { if (len + k > n) return false; memcpy(to + len, d, k); len += k; return true; }) && len == n;
  }
  bool missing() const { return last == 404; }                    // the last get: there is no such file
  // A file to the NAS. One that is there already is only replaced by move(), so a transfer that breaks off harms nothing.
  bool put(const NasServer &s, const String &path, size_t n, std::function<void(uint8_t *, size_t)> fill, std::function<void()> rewind) {
    return changed(request(s, fullPath(s, path), [&] {
      http.setTimeout(20000);                                      // the server may need a moment to store it
      http.addHeader("Content-Type", "application/octet-stream");
      rewind();
      Source body(fill, n);
      return http.sendRequest("PUT", &body, n);
    }));
  }
  bool move(const NasServer &s, const String &from, const String &to) {
    const std::string dest = percentEncode(fullPath(s, to));
    String site = String(s.https ? "https://" : "http://") + s.host;
    if (s.port != (s.https ? 443 : 80)) site += String(":") + s.port;
    auto ask = [&](const String &where) { return changed(request(s, fullPath(s, from), [&] {
      http.setTimeout(20000);
      http.addHeader("Destination", where);
      http.addHeader("Overwrite", "T");
      return http.sendRequest("MOVE");
    })); };
    // behind a proxy a server may not know itself by the name we use: then the path alone
    return ask(site + dest.c_str()) || (last >= 400 && last != 401 && last != 403 && ask(dest.c_str()));
  }
  void idle() { if (inUse && millis() - lastUse > 10000) drop(); }  // do not keep the server waiting for ever

private:
  WiFiClient plain; WiFiClientSecure secure; HTTPClient http;
  String server; int last = 0; bool inUse = false, kept = false; uint32_t lastUse = 0;

  struct Sink : Stream {                                           // what HTTPClient writes the body to
    Data &data; bool stopped = false;
    explicit Sink(Data &d) : data(d) {}
    size_t write(const uint8_t *p, size_t n) override { if (!stopped && data(p, n)) return n; stopped = true; return 0; }
    size_t write(uint8_t c) override { return write(&c, 1); }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
  };
  struct Source : Stream {                                         // what HTTPClient reads a file to send from
    std::function<void(uint8_t *, size_t)> &fill; size_t left;
    Source(std::function<void(uint8_t *, size_t)> &f, size_t n) : fill(f), left(n) {}
    int available() override { return left; }
    size_t readBytes(char *p, size_t n) override { if (n > left) n = left; fill((uint8_t *)p, n); left -= n; return n; }
    int read() override { uint8_t c; return readBytes((char *)&c, 1) ? c : -1; }
    int peek() override { return -1; }
    size_t write(uint8_t) override { return 0; }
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
  bool changed(int code) {
    last = code;
    const bool ok = code == 200 || code == 201 || code == 204;
    if (!ok) explain(code);
    drop();                                                        // some answers have no length: not worth waiting for
    lastUse = millis();
    return ok;
  }
  void explain(int code) {
    if (code == 401 || code == 403) error = "the NAS refuses the user name or password";
    else if (code == 404) error = "not found on the NAS";
    else if (code < 0) error = "no answer from the NAS (" + HTTPClient::errorToString(code) + ")";
    else error = "the NAS answers with code " + String(code);
  }
  bool finish(int code, int wanted, Data data) {
    bool ok = false, clean = false;
    last = code;
    if (code == wanted) {
      Sink sink(data);
      const int n = http.writeToStream(&sink);
      ok = n >= 0 && !sink.stopped;
      if (!ok) error = sink.stopped ? String("wrong size") : "the transfer broke off (" + HTTPClient::errorToString(n) + ")";
      clean = ok;
    } else {
      explain(code);
      if (code == 404 && http.getSize() >= 0) {                    // read its message, and the connection can stay
        Data none = [](const uint8_t *, size_t) { return true; };
        Sink sink(none);
        clean = !http.getSize() || http.writeToStream(&sink) >= 0;
      }
    }
    if (clean) http.end(); else drop();
    lastUse = millis();
    return ok;
  }
};
