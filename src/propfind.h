// Reads a WebDAV folder listing (a PROPFIND "multistatus" reply) as it comes in,
// in pieces of any size. No Arduino here: test/propfind_test.cpp runs it on a PC.
#pragma once
#include <stdint.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <functional>
#include <string>

inline std::string percentDecode(const std::string &s) {
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size() && isxdigit((uint8_t)s[i + 1]) && isxdigit((uint8_t)s[i + 2])) {
      o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
      i += 2;
    } else o += s[i];
  }
  return o;
}
inline std::string percentEncode(const std::string &path) {      // leaves the slashes
  static const char hex[] = "0123456789ABCDEF";
  std::string o;
  for (const char ch : path) {
    const uint8_t c = ch;
    if (isalnum(c) && c < 0x80) o += ch;
    else if (c == '/' || c == '-' || c == '_' || c == '.' || c == '~') o += ch;
    else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
  }
  return o;
}

class Propfind {
public:
  struct Item { std::string name; uint32_t size = 0; bool dir = false; };
  // folder: the path that was asked for, not encoded. Its own entry is left out.
  Propfind(const std::string &folder, std::function<void(const Item &)> found) : self(trim(folder)), found(found) {}
  void feed(const char *p, size_t n) { for (size_t i = 0; i < n; i++) feed(p[i]); }

private:
  static const size_t LONGEST = 1024;            // of a tag or a text; the rest is dropped
  std::string self, tag, text, href;
  std::function<void(const Item &)> found;
  bool inTag = false, first = true;
  Item item;

  static std::string trim(std::string s) { while (!s.empty() && s.back() == '/') s.pop_back(); return s; }
  static std::string last(const std::string &s) { return s.substr(s.rfind('/') + 1); }   // npos + 1 is 0
  static std::string unescape(std::string s) {
    static const char *const from[] = {"&lt;", "&gt;", "&quot;", "&apos;", "&#39;", "&amp;"}, to[] = "<>\"''&";
    for (int k = 0; k < 6; k++)
      for (size_t at = 0; (at = s.find(from[k], at)) != std::string::npos; at++) s.replace(at, strlen(from[k]), 1, to[k]);
    return s;
  }
  void feed(char c) {
    if (c == '<') { inTag = true; tag.clear(); }
    else if (c == '>' && inTag) { inTag = false; endOfTag(); text.clear(); }
    else if (inTag) { if (tag.size() < LONGEST) tag += c; }
    else if (text.size() < LONGEST) text += c;
  }
  void endOfTag() {
    const bool closing = !tag.empty() && tag[0] == '/';
    std::string name = tag.substr(closing, tag.find_first_of(" \t\r\n/", closing) - closing);
    name = name.substr(name.find(':') + 1);      // whatever namespace prefix the server uses
    if (!closing) {
      if (name == "response") { item = Item(); href.clear(); }
      else if (name == "collection") item.dir = true;
    } else if (name == "href") { if (href.empty()) href = text; }
    else if (name == "getcontentlength") item.size = strtoul(text.c_str(), nullptr, 10);
    else if (name == "response") endOfItem();
  }
  void endOfItem() {
    std::string path = percentDecode(unescape(href));
    const size_t begin = path.find_first_not_of(" \t\r\n"), host = path.find("://");
    if (host != std::string::npos) { const size_t s = path.find('/', host + 3); path = s == std::string::npos ? "/" : path.substr(s); }
    else if (begin != std::string::npos && begin) path = path.substr(begin);
    path = trim(path);
    item.name = last(path);
    // behind a proxy the server may know the folder by another path; it still comes first
    const bool own = path == self || (first && item.dir && item.name == last(self));
    first = false;
    if (!own && !item.name.empty()) found(item);
  }
};
