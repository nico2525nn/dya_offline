// SPDX-License-Identifier: GPL-3.0-or-later
// CSS colours and the "[bold ]<n>px <family>" fonts of Canvas2D.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "c2d.h"

namespace rt::c2d {

bool parseColor(const std::string& in, Color* c) {
  std::string s;
  for (char ch : in)
    if (ch != ' ') s += (char)tolower((unsigned char)ch);
  auto hex = [](char h) { return h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : -1; };
  float r, g, b, a = 1;
  if (!s.empty() && s[0] == '#') {
    if (s.size() == 4 || s.size() == 5) {
      for (size_t i = 1; i < s.size(); i++)
        if (hex(s[i]) < 0) return false;
      r = hex(s[1]) * 17 / 255.f;
      g = hex(s[2]) * 17 / 255.f;
      b = hex(s[3]) * 17 / 255.f;
      if (s.size() == 5) a = hex(s[4]) * 17 / 255.f;
    } else if (s.size() == 7 || s.size() == 9) {
      for (size_t i = 1; i < s.size(); i++)
        if (hex(s[i]) < 0) return false;
      r = (hex(s[1]) * 16 + hex(s[2])) / 255.f;
      g = (hex(s[3]) * 16 + hex(s[4])) / 255.f;
      b = (hex(s[5]) * 16 + hex(s[6])) / 255.f;
      if (s.size() == 9) a = (hex(s[7]) * 16 + hex(s[8])) / 255.f;
    } else
      return false;
  } else if (s.rfind("rgb", 0) == 0) {
    size_t o = s.find('('), e = s.find(')');
    if (o == std::string::npos || e == std::string::npos) return false;
    float v[4] = {0, 0, 0, 1};
    int n = 0;
    std::string body = s.substr(o + 1, e - o - 1);
    size_t p = 0;
    while (n < 4 && p <= body.size()) {
      size_t q = body.find(',', p);
      std::string t = body.substr(p, q == std::string::npos ? std::string::npos : q - p);
      bool pct = !t.empty() && t.back() == '%';
      v[n] = strtof(t.c_str(), nullptr) * (pct ? (n < 3 ? 2.55f : 0.01f) : 1);
      n++;
      if (q == std::string::npos) break;
      p = q + 1;
    }
    if (n < 3) return false;
    r = std::min(255.f, std::max(0.f, v[0])) / 255.f;
    g = std::min(255.f, std::max(0.f, v[1])) / 255.f;
    b = std::min(255.f, std::max(0.f, v[2])) / 255.f;
    a = std::min(1.f, std::max(0.f, v[3]));
  } else {
    static const std::unordered_map<std::string, uint32_t> named = {{"black", 0x000000}, {"white", 0xffffff},
        {"red", 0xff0000}, {"green", 0x008000}, {"blue", 0x0000ff}, {"yellow", 0xffff00}, {"gray", 0x808080},
        {"grey", 0x808080}, {"orange", 0xffa500}, {"lime", 0x00ff00}, {"cyan", 0x00ffff}, {"magenta", 0xff00ff}};
    if (s == "transparent") {
      r = g = b = 0;
      a = 0;
    } else {
      auto it = named.find(s);
      if (it == named.end()) return false;
      r = ((it->second >> 16) & 255) / 255.f;
      g = ((it->second >> 8) & 255) / 255.f;
      b = (it->second & 255) / 255.f;
    }
  }
  c->r = r;
  c->g = g;
  c->b = b;
  c->a = a;
  return true;
}

std::string cssOf(const Color& c) {
  char buf[64];
  int r = (int)lroundf(c.r * 255), g = (int)lroundf(c.g * 255), b = (int)lroundf(c.b * 255);
  if (c.a >= 1)
    snprintf(buf, sizeof buf, "#%02x%02x%02x", r, g, b);
  else {
    char as[16];
    snprintf(as, sizeof as, "%g", roundf(c.a * 1000) / 1000);
    snprintf(buf, sizeof buf, "rgba(%d, %d, %d, %s)", r, g, b, as);
  }
  return buf;
}

const Font kDefaultFont;
const Spacing kNoSpacing;

// Values that are not there yet are made; pointers to them stay good.
template <typename T>
static const T* keep(const std::string& css, const T& v) {
  static std::unordered_map<std::string, T> known;
  return &known.emplace(css, v).first->second;
}

const Font* fontOf(const std::string& f) {
  // "[bold ]<n>px <family>"  (the only form the game uses); keep the rest of CSS font syntax out
  float px = -1;
  bool bold = false;
  size_t p = 0;
  while (p < f.size()) {
    size_t q = f.find(' ', p);
    std::string t = f.substr(p, q == std::string::npos ? std::string::npos : q - p);
    if (t == "bold" || t == "bolder" || t == "700" || t == "800" || t == "900")
      bold = true;
    else if (t.size() > 2 && t.compare(t.size() - 2, 2, "px") == 0)
      px = strtof(t.c_str(), nullptr);
    if (q == std::string::npos) break;
    p = q + 1;
  }
  if (!(px > 0)) return nullptr;
  return keep(f, Font{f, px, bold});
}

const Spacing* spacingOf(const std::string& v) {
  if (v == "normal") return &kNoSpacing;
  if (v.size() <= 2 || v.compare(v.size() - 2, 2, "px") != 0) return nullptr;
  return keep(v, Spacing{v, strtof(v.c_str(), nullptr)});
}

}  // namespace rt::c2d
