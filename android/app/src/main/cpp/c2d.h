// SPDX-License-Identifier: GPL-3.0-or-later
// Shared by the Canvas2D source files (c2d_*.cc, canvas2d.cc): the context's state and the layers
// below the JavaScript bindings (styles, text atlas, path geometry, GL drawing).
#pragma once
#include <string>
#include <vector>

#include "rt.h"

namespace rt::c2d {

struct Color {
  float r = 0, g = 0, b = 0, a = 1;
  std::string css = "#000000";
};

struct State {
  float m[6] = {1, 0, 0, 1, 0, 0};
  float alpha = 1;
  std::string comp = "source-over";
  Color fill, stroke;
  float lineWidth = 1, miterLimit = 10;
  std::string lineCap = "butt", lineJoin = "miter";
  std::string font = "10px sans-serif";
  float fontPx = 10;
  bool bold = false;
  std::string letterSpacing = "0px";
  float letterPx = 0;
  std::string textAlign = "start", textBaseline = "alphabetic";
  bool smoothing = true;
};

struct Pt {
  float x, y;
};

struct Sub {
  std::vector<Pt> pts;
  bool closed = false;
};

struct Canvas2D {
  Canvas* canvas;
  std::vector<State> stack;
  State s;
  std::vector<Sub> path;
};

inline Pt xf(const State& s, float x, float y) {
  return {s.m[0] * x + s.m[2] * y + s.m[4], s.m[1] * x + s.m[3] * y + s.m[5]};
}

// ---- c2d_style.cc: CSS colours and fonts. false / unchanged for strings a browser would ignore.
bool parseColor(const std::string& in, Color* c);
void parseFont(State& s, const std::string& f);

// ---- c2d_path.cc: geometry only (no GL)
using Polygons = std::vector<std::vector<Pt>>;
void addArc(std::vector<Sub>& path, const State& s, float x, float y, float r, float a0, float a1, bool ccw);
// The outline of a stroked path: a quad per segment plus joins and caps, all wound the same way, to
// be filled with non-zero winding (overlaps are covered once).
Polygons strokeOutline(const std::vector<Sub>& path, const State& s);

// ---- c2d_draw.cc: GL. Images, text and rectangles are quads collected into one batch.
constexpr int kAtlas = 2048;  // text atlas side. No smaller one: samplers round the coordinates differently then
constexpr float kNoClamp[4] = {-1e9f, -1e9f, 1e9f, 1e9f};

enum QuadMode { QUAD_IMAGE = 0, QUAD_TEXT = 1, QUAD_COLOR = 2 };

void bindTarget(Canvas* cv, bool clearing = false);
void markDrawn(Canvas* cv);
void batchFor(Canvas2D* c, GLuint tex);  // starts or continues a batch; tex 0: no image texture
void pushQuad(const float p[4][2], float u0, float v0, float u1, float v1, const float col[4], const float clampR[4],
    QuadMode mode, float aux = 0);
void premulColor(const Color& col, float alpha, float out[4]);
void fillPolygons(Canvas2D* c, const Polygons& polys, const Color& col, bool evenOdd = false);
void clearRectGL(Canvas2D* c, float x, float y, float w, float h);
void atlasUpload(int x, int y, int w, int h, int strideBytes, const void* coverage);
void drawForget(Canvas2D* c);  // the context is going away
void drawReset();              // the GL context is going away with all its objects

// ---- c2d_text.cc: text rasterized by the platform (Android Paint), kept in the atlas
struct TextEntry {
  int x = 0, y = 0, w = 0, h = 0;
  float ox = 0, oy = 0;
  bool ok = false;
};

float measure(const std::string& text, float px, bool bold, float letter);
// The text's bitmap in the atlas, rasterized at size px with a quarter-pixel pen offset (fx, fy).
TextEntry textEntry(const std::string& text, float px, bool bold, float letter, float fx, float fy);
void textReset();

}  // namespace rt::c2d
