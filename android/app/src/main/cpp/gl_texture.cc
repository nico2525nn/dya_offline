// SPDX-License-Identifier: GPL-3.0-or-later
// WebGL textures and pixels: uploads (typed arrays, images, canvases), parameters, readPixels.
#include "gl_state.h"

namespace rt::webgl {

// Texture images already specified (texture, target, level) -> format and size. Re-specifying
// the same format and size with data is done as a sub-image upload: the same result without the
// driver reallocating storage (three.js re-uploads bone matrices every frame this way).
struct TexSpec {
  GLint ifmt;
  GLsizei w, h;
  GLenum format, type;
};

static std::map<uint64_t, TexSpec> gTexSpecs;

static uint64_t specKey(WebGL* g, GLenum target, GLint level) {
  int unit = (int)(g->activeTexture - GL_TEXTURE0);
  if (unit < 0 || unit >= 32) return 0;
  GLuint tex = target == GL_TEXTURE_2D ? g->tex2d[unit] : g->texCube[unit];
  if (!tex) return 0;
  return ((uint64_t)tex << 24) | ((uint64_t)(target & 0xffff) << 8) | (uint64_t)(level & 0xff);
}

// For canvasToTexture
static GLuint gCopyProg = 0, gCopyVao = 0, gCopyFbo = 0;
static GLint gCopyRows = -1, gCopyDivide = -1;

void textureReset() {
  gTexSpecs.clear();
  gCopyProg = gCopyVao = gCopyFbo = 0;  // they went with the GL context
}

void textureForget(GLuint texture) {
  for (auto it = gTexSpecs.begin(); it != gTexSpecs.end();) {
    if ((it->first >> 24) == texture)
      it = gTexSpecs.erase(it);
    else
      ++it;
  }
}

static GLenum internalFormatFor(GLenum ifmt, GLenum format, GLenum type) {
  if (type == GL_FLOAT) {
    if (format == GL_RGBA) return GL_RGBA32F;
    if (format == GL_RGB) return GL_RGB32F;
    if (format == GL_LUMINANCE || format == GL_ALPHA) return format;
  }
  if (type == 0x8D61) {  // HALF_FLOAT_OES
    if (format == GL_RGBA) return GL_RGBA16F;
    if (format == GL_RGB) return GL_RGB16F;
  }
  if (format == 0x1902 /*DEPTH_COMPONENT*/)
    return type == GL_UNSIGNED_SHORT ? GL_DEPTH_COMPONENT16 : GL_DEPTH_COMPONENT24;
  if (format == 0x84F9 /*DEPTH_STENCIL*/) return GL_DEPTH24_STENCIL8;
  return ifmt;
}

static GLenum typeFor(GLenum type) {
  return type == 0x8D61 ? GL_HALF_FLOAT : type == 0x84FA ? GL_UNSIGNED_INT_24_8 : type;
}

static GLenum formatFor(GLenum format) { return format == 0x84F9 ? GL_DEPTH_STENCIL : format; }

static int bytesPerPixel(GLenum format, GLenum type) {
  int ch = format == GL_RGBA ? 4 : format == GL_RGB ? 3 : format == GL_LUMINANCE_ALPHA ? 2 : 1;
  if (type == GL_FLOAT) return ch * 4;
  if (type == 0x8D61 || type == GL_HALF_FLOAT) return ch * 2;
  if (type == GL_UNSIGNED_SHORT_5_6_5 || type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1)
    return 2;
  if (type == GL_UNSIGNED_SHORT) return ch * 2;
  if (type == GL_UNSIGNED_INT || type == 0x84FA) return 4;
  return ch;
}

// The image element behind an upload's source; null for other sources.
static Image* sourceImage(v8::Isolate* iso, Local<Value> src) {
  Local<Value> v;
  auto ctx = iso->GetCurrentContext();
  if (!src->IsObject() || !src.As<v8::Object>()->Get(ctx, v8str(iso, "__imgId")).ToLocal(&v) || !v->IsNumber())
    return nullptr;
  return imageById((int)num(ctx, v));
}

// Pixels of a canvas source as WebGL would upload them: top row first, then flipY/premultiply.
static bool sourcePixels(v8::Isolate* iso, Local<Value> src, WebGL* g, int* w, int* h, std::vector<uint8_t>* out) {
  if (!src->IsObject()) return false;
  auto ctx = iso->GetCurrentContext();
  auto o = src.As<v8::Object>();
  Local<Value> v;
  if (o->Get(ctx, v8str(iso, "__canvasId")).ToLocal(&v) && v->IsNumber()) {
    Canvas* c = canvasById((int)num(ctx, v));
    if (!c || c->kind == CanvasKind::None) return false;
    canvasMake(c);
    if (c->kind == CanvasKind::C2D) {
      canvasResolve(c);
      c->copied = true;
    } else
      canvasEnsureCleared(c);
    *w = c->w;
    *h = c->h;
    out->resize((size_t)c->w * c->h * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, c->fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, c->w, c->h, GL_RGBA, GL_UNSIGNED_BYTE, out->data());  // bottom row first, premultiplied
    gGLOwner = GL_OWNER_NONE;
    // to top row first
    size_t row = (size_t)c->w * 4;
    std::vector<uint8_t> tmp(row);
    for (int y = 0; y < c->h / 2; y++) {
      memcpy(tmp.data(), &(*out)[y * row], row);
      memcpy(&(*out)[y * row], &(*out)[(c->h - 1 - y) * row], row);
      memcpy(&(*out)[(c->h - 1 - y) * row], tmp.data(), row);
    }
    if (!g->premultiply && c->kind == CanvasKind::C2D) {
      for (size_t i = 0; i + 3 < out->size(); i += 4) {
        unsigned al = (*out)[i + 3];
        if (al == 0) {
          (*out)[i] = (*out)[i + 1] = (*out)[i + 2] = 0;
          continue;
        }
        if (al == 255) continue;
        for (int k = 0; k < 3; k++) {
          unsigned c2 = ((*out)[i + k] * 255 + al / 2) / al;
          (*out)[i + k] = (uint8_t)(c2 > 255 ? 255 : c2);
        }
      }
    }
  } else {
    return false;
  }
  if (g->flipY) {
    size_t row = (size_t)*w * 4;
    std::vector<uint8_t> tmp(row);
    for (int y = 0; y < *h / 2; y++) {
      memcpy(tmp.data(), &(*out)[y * row], row);
      memcpy(&(*out)[y * row], &(*out)[(*h - 1 - y) * row], row);
      memcpy(&(*out)[(*h - 1 - y) * row], tmp.data(), row);
    }
  }
  return true;
}

// A 2D canvas into the bound texture by the GPU, with the same bytes as sourcePixels and an upload give: reading
// the canvas back would wait for everything drawn so far. False: not done (nothing has changed then).
static bool canvasToTexture(
    v8::Isolate* iso, Local<Value> src, WebGL* g, GLenum target, GLint level, GLenum ifmt, GLenum format, GLenum type) {
  if (target != GL_TEXTURE_2D || level != 0 || ifmt != GL_RGBA || format != GL_RGBA || type != GL_UNSIGNED_BYTE)
    return false;
  int unit = (int)(g->activeTexture - GL_TEXTURE0);
  GLuint to = unit >= 0 && unit < 32 ? g->tex2d[unit] : 0;
  auto ctx = iso->GetCurrentContext();
  Local<Value> v;
  if (!to || !src->IsObject() || !src.As<v8::Object>()->Get(ctx, v8str(iso, "__canvasId")).ToLocal(&v) ||
      !v->IsNumber())
    return false;
  Canvas* c = canvasById((int)num(ctx, v));
  if (!c || c->kind != CanvasKind::C2D || c->w <= 0 || c->h <= 0) return false;
  canvasResolve(c);
  if (!c->tex) return false;
  c->copied = true;
  webglRestoreState();
  if (!gCopyProg) {
    gCopyProg = compileProgram(
        "#version 300 es\n"
        "void main(){ gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n",
        "#version 300 es\nprecision highp float; precision highp int; uniform highp sampler2D uTex;\n"
        "uniform int uRows; uniform bool uDivide; out vec4 o;\n"
        "void main(){ ivec2 at = ivec2(gl_FragCoord.xy); if (uRows > 0) at.y = uRows - 1 - at.y;\n"
        "uvec4 p = uvec4(texelFetch(uTex, at, 0) * 255.0 + 0.5);\n"
        "if (uDivide) p.rgb = p.a == 0u ? uvec3(0u) : min((p.rgb * 255u + p.a / 2u) / p.a, uvec3(255u));\n"
        "o = vec4(p) / 255.0; }\n");
    gCopyRows = glGetUniformLocation(gCopyProg, "uRows");
    gCopyDivide = glGetUniformLocation(gCopyProg, "uDivide");
    glGenVertexArrays(1, &gCopyVao);
    glGenFramebuffers(1, &gCopyFbo);
  }
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, to);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, c->w, c->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glBindFramebuffer(GL_FRAMEBUFFER, gCopyFbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, to, 0);
  bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (ok) {
    for (GLenum cap : kCaps) glDisable(cap);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, c->w, c->h);
    glUseProgram(gCopyProg);
    glUniform1i(gCopyRows, g->flipY ? 0 : c->h);  // the canvas has its bottom row first
    glUniform1i(gCopyDivide, !g->premultiply);
    glBindVertexArray(gCopyVao);
    glBindTexture(GL_TEXTURE_2D, c->tex);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
  restore(g);
  return ok;
}

static void convertRGBA(std::vector<uint8_t>* px, GLenum format, int w, int h) {
  if (format == GL_RGBA) return;
  int ch = format == GL_RGB ? 3 : format == GL_LUMINANCE_ALPHA ? 2 : 1;
  std::vector<uint8_t> o((size_t)w * h * ch);
  for (size_t i = 0, j = 0; i + 3 < px->size(); i += 4) {
    if (format == GL_RGB) {
      o[j++] = (*px)[i];
      o[j++] = (*px)[i + 1];
      o[j++] = (*px)[i + 2];
    } else if (format == GL_ALPHA)
      o[j++] = (*px)[i + 3];
    else if (format == GL_LUMINANCE)
      o[j++] = (*px)[i];
    else {
      o[j++] = (*px)[i];
      o[j++] = (*px)[i + 3];
    }
  }
  px->swap(o);
}

static void texImage2D(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTX;
  auto g = G(a);
  if (!g) return;
  GLenum target = U(0);
  GLint level = I(1);
  GLenum ifmt = U(2);
  if (a.Length() >= 9) {
    GLsizei w = I(3), h = I(4);
    GLenum format = U(6), type = U(7);
    if (w < 0 || h < 0 || I(5) != 0) {
      setErr(g, GL_INVALID_VALUE);
      return;
    }
    size_t need = 0;
    if (!pixelBytes(format, type, w, h, g->unpackAlignment, &need)) {
      setErr(g, GL_INVALID_ENUM);
      return;
    }
    if (need > kMaxUpload) {
      setErr(g, GL_OUT_OF_MEMORY);
      return;
    }
    Bytes b;
    const void* p = nullptr;
    std::vector<uint8_t> tmp;
    if (a[8]->IsNullOrUndefined()) {
      tmp.assign(need, 0);  // WebGL textures start zeroed
      p = tmp.data();
    } else if (viewBytes(a[8], &b)) {
      if (!viewMatchesType(a[8], type)) {
        setErr(g, GL_INVALID_OPERATION);
        return;
      }
      if (b.n < need) {
        setErr(g, GL_INVALID_OPERATION);
        return;
      }
      p = b.p;
      int bpp = bytesPerPixel(format, type);
      size_t rowRaw = (size_t)w * bpp,
             row = (rowRaw + g->unpackAlignment - 1) / g->unpackAlignment * g->unpackAlignment;
      if ((g->flipY || (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)) && h > 0) {
        tmp.assign((const uint8_t*)b.p, (const uint8_t*)b.p + need);
        if (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)
          for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
              uint8_t* q = &tmp[y * row + x * 4];
              for (int k = 0; k < 3; k++) q[k] = (uint8_t)((q[k] * q[3] + 127) / 255);
            }
        if (g->flipY) {
          std::vector<uint8_t> r(rowRaw);
          for (int y = 0; y < h / 2; y++) {
            memcpy(r.data(), &tmp[y * row], rowRaw);
            memcpy(&tmp[y * row], &tmp[(h - 1 - y) * row], rowRaw);
            memcpy(&tmp[(h - 1 - y) * row], r.data(), rowRaw);
          }
        }
        p = tmp.data();
      }
    } else {
      setErr(g, GL_INVALID_VALUE);
      return;
    }
    GLint ifm = internalFormatFor(ifmt, format, type);
    uint64_t key = specKey(g, target, level);
    if (key && p) {
      auto it = gTexSpecs.find(key);
      if (it != gTexSpecs.end() && it->second.ifmt == ifm && it->second.w == w && it->second.h == h &&
          it->second.format == format && it->second.type == type) {
        glTexSubImage2D(target, level, 0, 0, w, h, formatFor(format), typeFor(type), p);
        return;
      }
    }
    glTexImage2D(target, level, ifm, w, h, 0, formatFor(format), typeFor(type), p);
    if (key) gTexSpecs[key] = {ifm, w, h, format, type};
    return;
  }
  {
    uint64_t key = specKey(g, target, level);
    if (key) gTexSpecs.erase(key);
  }
  GLenum format = U(3), type = U(4);
  if (canvasToTexture(iso, a[5], g, target, level, ifmt, format, type)) return;
  if (Image* im = sourceImage(iso, a[5])) {
    im->raw = true;
    imageUpload(
        im, target, level, true, internalFormatFor(ifmt, format, type), 0, 0, {g->flipY, g->premultiply, format});
    glPixelStorei(GL_UNPACK_ALIGNMENT, g->unpackAlignment);
    return;
  }
  int w = 0, h = 0;
  std::vector<uint8_t> px;
  if (!sourcePixels(iso, a[5], g, &w, &h, &px)) return;
  if (gGLOwner != GL_OWNER_WEBGL) restore(g);
  convertRGBA(&px, format, w, h);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(target, level, internalFormatFor(ifmt, format, type), w, h, 0, format, typeFor(type), px.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, g->unpackAlignment);
}

static void texSubImage2D(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTX;
  auto g = G(a);
  if (!g) return;
  if (a.Length() >= 9) {
    Bytes b;
    GLsizei w = I(4), h = I(5);
    GLenum format = U(6), type = U(7);
    if (w < 0 || h < 0 || !viewBytes(a[8], &b)) {
      setErr(g, GL_INVALID_VALUE);
      return;
    }
    size_t need = 0;
    if (!pixelBytes(format, type, w, h, g->unpackAlignment, &need)) {
      setErr(g, GL_INVALID_ENUM);
      return;
    }
    if (!viewMatchesType(a[8], type) || b.n < need) {
      setErr(g, GL_INVALID_OPERATION);
      return;
    }
    if (!need) return;
    const void* p = b.p;
    std::vector<uint8_t> tmp;
    if (g->flipY || (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)) {
      int bpp = bytesPerPixel(format, type);
      size_t rowRaw = (size_t)w * bpp,
             row = (rowRaw + g->unpackAlignment - 1) / g->unpackAlignment * g->unpackAlignment;
      tmp.assign((const uint8_t*)b.p, (const uint8_t*)b.p + need);
      if (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)
        for (int y = 0; y < h; y++)
          for (int x = 0; x < w; x++) {
            uint8_t* q = &tmp[y * row + x * 4];
            for (int k = 0; k < 3; k++) q[k] = (uint8_t)((q[k] * q[3] + 127) / 255);
          }
      if (g->flipY) {
        std::vector<uint8_t> r(rowRaw);
        for (int y = 0; y < h / 2; y++) {
          memcpy(r.data(), &tmp[y * row], rowRaw);
          memcpy(&tmp[y * row], &tmp[(h - 1 - y) * row], rowRaw);
          memcpy(&tmp[(h - 1 - y) * row], r.data(), rowRaw);
        }
      }
      p = tmp.data();
    }
    glTexSubImage2D(U(0), I(1), I(2), I(3), w, h, formatFor(format), typeFor(type), p);
    return;
  }
  if (Image* im = sourceImage(iso, a[6])) {
    im->raw = true;
    imageUpload(im, U(0), I(1), false, 0, I(2), I(3), {g->flipY, g->premultiply, U(4)});
    glPixelStorei(GL_UNPACK_ALIGNMENT, g->unpackAlignment);
    return;
  }
  int w = 0, h = 0;
  std::vector<uint8_t> px;
  if (!sourcePixels(iso, a[6], g, &w, &h, &px)) return;
  if (gGLOwner != GL_OWNER_WEBGL) restore(g);
  convertRGBA(&px, U(4), w, h);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexSubImage2D(U(0), I(1), I(2), I(3), w, h, U(4), typeFor(U(5)), px.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, g->unpackAlignment);
}

static void texParameterf(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glTexParameterf(U(0), U(1), F(2));
}

static void texParameteri(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glTexParameteri(U(0), U(1), I(2));
}

static void pixelStorei(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLenum p = U(0);
  if (p == 0x9240)
    g->flipY = num(ctx, a[1]) != 0;
  else if (p == 0x9241)
    g->premultiply = num(ctx, a[1]) != 0;
  else if (p == 0x9243) {
  } else if (p == GL_UNPACK_ALIGNMENT || p == GL_PACK_ALIGNMENT) {
    GLint v = I(1);
    if (v != 1 && v != 2 && v != 4 && v != 8) {
      setErr(g, GL_INVALID_VALUE);
      return;
    }  // row sizes are computed with it
    (p == GL_UNPACK_ALIGNMENT ? g->unpackAlignment : g->packAlignment) = v;
    glPixelStorei(p, v);
  } else
    setErr(g, GL_INVALID_ENUM);
}

static void readPixels(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLsizei w = I(2), h = I(3);
  GLenum format = U(4), type = U(5);
  if (w < 0 || h < 0) {
    setErr(g, GL_INVALID_VALUE);
    return;
  }
  // WebGL 1: RGBA/UNSIGNED_BYTE always; RGBA/FLOAT for float framebuffers
  if (format != GL_RGBA || (type != GL_UNSIGNED_BYTE && type != GL_FLOAT)) {
    setErr(g, GL_INVALID_OPERATION);
    return;
  }
  if (!a[6]->IsArrayBufferView()) {
    setErr(g, GL_INVALID_VALUE);
    return;
  }
  if (!viewMatchesType(a[6], type)) {
    setErr(g, GL_INVALID_OPERATION);
    return;
  }
  size_t need = 0;
  if (!pixelBytes(format, type, w, h, g->packAlignment, &need)) {
    setErr(g, GL_INVALID_ENUM);
    return;
  }
  auto view = a[6].As<v8::ArrayBufferView>();
  if (view->ByteLength() < need) {
    setErr(g, GL_INVALID_OPERATION);
    return;
  }
  if (!need) return;
  lazyClear(g);
  glReadPixels(I(0), I(1), w, h, format, type, viewData(view));
}

FnList textureFns() {
  return {
#define X(n) {#n, n},
      X(pixelStorei) X(readPixels) X(texImage2D) X(texParameterf) X(texParameteri) X(texSubImage2D)
#undef X
  };
}

}  // namespace rt::webgl
