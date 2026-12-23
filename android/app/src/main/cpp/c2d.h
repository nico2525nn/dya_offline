// SPDX-License-Identifier: GPL-3.0-or-later
// Shared by the Canvas2D source files (c2d_*.cc, canvas2d.cc): the context's state and the layers
// below the JavaScript bindings (styles, text atlas, path geometry, GL drawing).
#pragma once
#include <string>
#include <vector>

#include "c2d_list.h"
#include "rt.h"

namespace rt::c2d {

struct Color {
  float r = 0, g = 0, b = 0, a = 1;
};

std::string cssOf(const Color& c);  // as browsers write it: #rrggbb, or rgba(...)

// Compositing, in the order of kComps; blendFor (c2d_draw.cc) has the GL functions.
enum Comp : uint8_t {
  COMP_SOURCE_OVER,
  COMP_LIGHTER,
  COMP_COPY,
  COMP_DESTINATION_OUT,
  COMP_DESTINATION_IN,
  COMP_SOURCE_ATOP,
  COMP_DESTINATION_OVER,
  COMP_XOR,
};

inline constexpr const char* kComps[] = {
    "source-over", "lighter", "copy", "destination-out", "destination-in", "source-atop", "destination-over", "xor"};

enum LineCap : uint8_t { CAP_BUTT, CAP_ROUND, CAP_SQUARE };

inline constexpr const char* kLineCaps[] = {"butt", "round", "square"};

enum LineJoin : uint8_t { JOIN_MITER, JOIN_ROUND, JOIN_BEVEL };

inline constexpr const char* kLineJoins[] = {"miter", "round", "bevel"};

enum TextAlign : uint8_t { ALIGN_START, ALIGN_END, ALIGN_LEFT, ALIGN_RIGHT, ALIGN_CENTER };

inline constexpr const char* kTextAligns[] = {"start", "end", "left", "right", "center"};

enum TextBaseline : uint8_t { BASE_ALPHABETIC, BASE_TOP, BASE_HANGING, BASE_MIDDLE, BASE_IDEOGRAPHIC, BASE_BOTTOM };

inline constexpr const char* kTextBaselines[] = {"alphabetic", "top", "hanging", "middle", "ideographic", "bottom"};

// Strings the page set and may read back, with what they mean; kept for good (there are few).
struct Font {
  std::string css = "10px sans-serif";
  float px = 10;
  bool bold = false;
};

struct Spacing {
  std::string css = "0px";
  float px = 0;
};

const Font* fontOf(const std::string& css);  // nullptr for strings a browser would ignore
const Spacing* spacingOf(const std::string& css);
extern const Font kDefaultFont;
extern const Spacing kNoSpacing;

struct State {
  float m[6] = {1, 0, 0, 1, 0, 0};
  float alpha = 1;
  Color fill, stroke;
  float lineWidth = 1, miterLimit = 10;
  const Font* font = &kDefaultFont;
  const Spacing* spacing = &kNoSpacing;
  Comp comp = COMP_SOURCE_OVER;
  LineCap lineCap = CAP_BUTT;
  LineJoin lineJoin = JOIN_MITER;
  TextAlign textAlign = ALIGN_START;
  TextBaseline textBaseline = BASE_ALPHABETIC;
  bool smoothing = true;
};

struct Pt {
  float x, y;
};

struct Sub {
  std::vector<Pt> pts;
  bool closed = false;
};

// What a buffer holds: the canvas' steps up to some point.
struct Contents {
  unsigned serial = 0;         // the buffer's allocation; another one: nothing is known about it
  uint64_t gen = 0, base = 0;  // see Canvas2D
  bool inGoes = false;         // drawn on later: edges are not blended to the last bit as in one go
  List list;
};

struct Canvas2D {
  Canvas* canvas;
  std::vector<State> stack;
  State s;
  std::vector<Sub> path;
  // Drawing is only recorded; the GPU gets what differs from the buffer at hand when the canvas is shown or
  // read. The list starts at the last clear of the whole canvas (gen counts them) or, with base != 0, on
  // top of pixels that exist only in the canvas' own texture (settle).
  List list;
  uint64_t gen = 1, base = 0;
  Contents tex, show[kShowBufs];
};

inline Pt xf(const State& s, float x, float y) {
  return {s.m[0] * x + s.m[2] * y + s.m[4], s.m[1] * x + s.m[3] * y + s.m[5]};
}

// ---- c2d_style.cc: CSS colours and fonts. false / nullptr for strings a browser would ignore.
bool parseColor(const std::string& in, Color* c);

// ---- c2d_path.cc: geometry only (no GL)
void addArc(std::vector<Sub>& path, const State& s, float x, float y, float r, float a0, float a1, bool ccw);
// Both append triangles (x, y of three corners each). A polygon as a fan around its first corner:
void addFan(std::vector<float>& triangles, const Pt* p, size_t n);
// The outline of a stroked path: a quad per segment plus joins and caps, all wound the same way, to
// be filled with non-zero winding (overlaps are covered once).
void addStroke(std::vector<float>& triangles, const std::vector<Sub>& path, const State& s);

// ---- c2d_draw.cc: recording, and drawing what was recorded with GL
constexpr int kAtlas = 2048;  // text atlas side
constexpr float kNoClamp[4] = {-1e9f, -1e9f, 1e9f, 1e9f};

// A quad with corners TL, TR, BL, BR; the rest of op is set by the caller.
void addQuad(Canvas2D* c, Op& op, const Pt (&corners)[4]);
void addImage(Canvas2D* c, Op& op, const Pt (&corners)[4], bool ofCanvas);
// Fills the triangles appended to list.tris from `first` on.
void addTriangles(Canvas2D* c, size_t first, const Color& col, bool evenOdd = false);
void addClear(Canvas2D* c, float x, float y, float w, float h);
void premulColor(const Color& col, float alpha, float out[4]);
void atlasUpload(int x, int y, int w, int h, int strideBytes, const void* coverage);
void atlasRestarts();          // what is in the atlas is given up: recorded text is drawn first
void drawForget(Canvas2D* c);  // the context is going away
void drawAdd(Canvas2D* c);
void drawReset();  // the GL context is going away with all its objects

// ---- c2d_text.cc: text rasterized by the platform (Android Paint), kept in the atlas
struct TextEntry {
  int x = 0, y = 0, w = 0, h = 0;
  float ox = 0, oy = 0;
  bool ok = false;
};

struct Measured {
  float width = 0;
  v8::Global<v8::Object> metrics;  // what measureText returned for it
};

// The page's strings by number, so that looking up what is known about them needs no conversion.
uint32_t textId(v8::Isolate* iso, v8::Local<v8::String> s);
// nullptr: could not be measured this time
Measured* measure(v8::Isolate* iso, v8::Local<v8::String> s, uint32_t id, const State& st);
// The text's bitmap in the atlas, rasterized at the font's size times scale with the pen fx (quarters of a
// pixel) to the right of a whole pixel.
TextEntry textEntry(v8::Isolate* iso, v8::Local<v8::String> s, uint32_t id, const State& st, float scale, float fx);
void textReset();

}  // namespace rt::c2d
