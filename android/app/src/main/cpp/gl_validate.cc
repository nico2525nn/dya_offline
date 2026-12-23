// SPDX-License-Identifier: GPL-3.0-or-later
// WebGL 1's argument rules, checked before anything reaches GL (whose drivers read out of range
// instead of reporting an error).
#include "gl_state.h"

namespace rt::webgl {

int typeSize(GLenum type) {
  switch (type) {
    case GL_BYTE:
    case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT: return 2;
    case GL_FLOAT:
    case GL_UNSIGNED_INT:
    case GL_INT: return 4;
    default: return 0;
  }
}

// How many vertices an attribute's buffer holds from its offset on (0 if not even one).
static int64_t attribVertices(WebGL* g, const Attrib& at) {
  auto it = g->bufs.find(at.buffer);
  if (it == g->bufs.end()) return 0;
  int64_t elem = (int64_t)typeSize(at.type) * at.size;
  int64_t stride = at.stride ? at.stride : elem;
  int64_t size = it->second.size;
  if (elem <= 0 || at.offset + elem > size) return 0;
  return (size - at.offset - elem) / stride + 1;
}

// Every enabled attribute must have a buffer holding vertex `vertexEnd - 1` (and, for instanced
// attributes, the data for `instances`). Otherwise GL would read past the buffer (or, with no
// buffer bound, from client memory).
static bool attribsCover(WebGL* g, int64_t vertexEnd, int64_t instances) {
  for (auto& at : g->attribs) {
    if (!at.enabled) continue;
    if (!at.buffer) {
      setErr(g, GL_INVALID_OPERATION);
      return false;
    }
    int64_t n = attribVertices(g, at);
    int64_t need = at.divisor ? (instances + at.divisor - 1) / at.divisor : vertexEnd;
    if (need > n) {
      setErr(g, GL_INVALID_OPERATION);
      return false;
    }
  }
  return true;
}

bool checkDrawArrays(WebGL* g, GLint first, GLsizei count, GLsizei instances) {
  if (first < 0 || count < 0 || instances < 0) {
    setErr(g, GL_INVALID_VALUE);
    return false;
  }
  if (count == 0 || instances == 0) return false;  // nothing to draw (not an error)
  return attribsCover(g, (int64_t)first + count, instances);
}

static const int64_t kMaxOffset = 0x7fffffff;  // larger than any buffer; keeps the sums below from overflowing

// A byte offset from the page; NaN and values no buffer can hold become -1 (INVALID_VALUE).
int64_t offsetOf(double d) { return d >= 0 && d <= (double)kMaxOffset ? (int64_t)d : -1; }

bool checkDrawElements(WebGL* g, GLsizei count, GLenum type, int64_t offset, GLsizei instances) {
  int ts = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
  if (!ts) {
    setErr(g, GL_INVALID_ENUM);
    return false;
  }
  if (count < 0 || offset < 0 || offset > kMaxOffset || instances < 0) {
    setErr(g, GL_INVALID_VALUE);
    return false;
  }
  if (offset % ts) {
    setErr(g, GL_INVALID_OPERATION);
    return false;
  }
  if (!g->elementBuffer) {
    setErr(g, GL_INVALID_OPERATION);
    return false;
  }
  if (count == 0 || instances == 0) return false;
  auto& b = g->bufs[g->elementBuffer];
  if (offset + (int64_t)count * ts > (int64_t)b.data.size()) {
    setErr(g, GL_INVALID_OPERATION);
    return false;
  }
  uint64_t key = ((uint64_t)ts << 60) | ((uint64_t)offset << 30) | (uint64_t)count;
  auto it = b.maxIndex.find(key);
  uint32_t mx = 0;
  if (it != b.maxIndex.end())
    mx = it->second;
  else {
    const uint8_t* p = b.data.data() + offset;
    for (GLsizei i = 0; i < count; i++) {
      uint32_t v = ts == 1 ? p[i] : ts == 2 ? ((const uint16_t*)p)[i] : ((const uint32_t*)p)[i];
      if (v > mx) mx = v;
    }
    if (b.maxIndex.size() > 4096) b.maxIndex.clear();
    b.maxIndex.emplace(key, mx);
  }
  return attribsCover(g, (int64_t)mx + 1, instances);
}

// Bytes WebGL needs in a pixel array of w x h with the given row alignment (0 if invalid).
bool pixelBytes(GLenum format, GLenum type, GLsizei w, GLsizei h, int align, size_t* need) {
  int ch = format == GL_RGBA                                                                        ? 4
           : format == GL_RGB                                                                       ? 3
           : format == GL_LUMINANCE_ALPHA                                                           ? 2
           : (format == GL_LUMINANCE || format == GL_ALPHA || format == 0x1902 /*DEPTH_COMPONENT*/) ? 1
           : format == 0x84F9 /*DEPTH_STENCIL*/                                                     ? 1
                                                                                                    : 0;
  if (!ch) return false;
  int bpp;
  switch (type) {
    case GL_UNSIGNED_BYTE: bpp = ch; break;
    case GL_FLOAT: bpp = ch * 4; break;
    case 0x8D61:
    case GL_HALF_FLOAT: bpp = ch * 2; break;  // HALF_FLOAT_OES
    case GL_UNSIGNED_SHORT_5_6_5:
    case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_5_5_5_1: bpp = 2; break;
    case GL_UNSIGNED_SHORT: bpp = 2; break;
    case GL_UNSIGNED_INT:
    case 0x84FA /*UNSIGNED_INT_24_8*/: bpp = 4; break;
    default: return false;
  }
  if (w <= 0 || h <= 0) {
    *need = 0;
    return true;
  }
  if (align != 1 && align != 2 && align != 4 && align != 8) align = 4;
  size_t row = (size_t)w * bpp, stride = (row + align - 1) / align * align;
  *need = stride * (size_t)(h - 1) + row;
  return true;
}

// The typed array kind WebGL requires for pixel data of this type.
bool viewMatchesType(Local<Value> v, GLenum type) {
  switch (type) {
    case GL_UNSIGNED_BYTE: return v->IsUint8Array() || v->IsUint8ClampedArray();
    case GL_FLOAT: return v->IsFloat32Array();
    case GL_UNSIGNED_SHORT:
    case GL_UNSIGNED_SHORT_5_6_5:
    case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_5_5_5_1:
    case 0x8D61: return v->IsUint16Array();
    case GL_UNSIGNED_INT:
    case 0x84FA: return v->IsUint32Array();
    default: return false;
  }
}

}  // namespace rt::webgl
