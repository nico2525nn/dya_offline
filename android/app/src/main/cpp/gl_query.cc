// SPDX-License-Identifier: GPL-3.0-or-later
// WebGL queries: get*, is*, errors and extensions (with the functions the extensions add).
#include "gl_state.h"

namespace rt::webgl {

static Local<v8::Object> activeInfo(v8::Isolate* iso, GLint size, GLenum type, const char* name) {
  auto ctx = iso->GetCurrentContext();
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "size"), v8::Integer::New(iso, size)).Check();
  o->Set(ctx, v8str(iso, "type"), v8::Integer::NewFromUnsigned(iso, type)).Check();
  o->Set(ctx, v8str(iso, "name"), v8str(iso, name)).Check();
  return o;
}

static void getActiveAttrib(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  char name[256];
  GLint size = 0;
  GLenum type = 0;
  GLsizei len = 0;
  glGetActiveAttrib(unwrap(a[0]), U(1), sizeof name, &len, &size, &type, name);
  if (len <= 0) {
    a.GetReturnValue().SetNull();
    return;
  }
  a.GetReturnValue().Set(activeInfo(a.GetIsolate(), size, type, name));
}

static void getActiveUniform(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  char name[256];
  GLint size = 0;
  GLenum type = 0;
  GLsizei len = 0;
  glGetActiveUniform(unwrap(a[0]), U(1), sizeof name, &len, &size, &type, name);
  if (len <= 0) {
    a.GetReturnValue().SetNull();
    return;
  }
  a.GetReturnValue().Set(activeInfo(a.GetIsolate(), size, type, name));
}

static void getAttribLocation(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  a.GetReturnValue().Set(glGetAttribLocation(unwrap(a[0]), str(a.GetIsolate(), a[1]).c_str()));
}

static void getError(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  GLenum e = g->error;
  g->error = GL_NO_ERROR;
  if (e == GL_NO_ERROR) e = glGetError();
  a.GetReturnValue().Set((uint32_t)e);
}

// Whether the GL driver lists an extension (WebGL shaders go to it as GLSL ES 1.00, so shader
// extensions must be the driver's own).
static bool hasGLExtension(const char* name) {
  static std::vector<std::string> exts;
  static bool loaded = false;
  if (!loaded) {
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++) {
      const char* e = (const char*)glGetStringi(GL_EXTENSIONS, i);
      if (e) exts.push_back(e);
    }
    loaded = true;
  }
  for (auto& e : exts)
    if (e == name) return true;
  return false;
}

// WebGL extensions offered: core in GLES 3 (instancing, uint indices, float/half-float textures,
// depth textures) or present in the driver.
static bool webglExtensionSupported(const std::string& n) {
  if (n == "ANGLE_instanced_arrays" || n == "OES_element_index_uint" || n == "OES_texture_float" ||
      n == "OES_texture_half_float" || n == "OES_texture_half_float_linear" || n == "WEBGL_depth_texture")
    return true;
  if (n == "OES_texture_float_linear") return hasGLExtension("GL_OES_texture_float_linear");
  if (n == "OES_standard_derivatives") return hasGLExtension("GL_OES_standard_derivatives");
  if (n == "EXT_frag_depth") return hasGLExtension("GL_EXT_frag_depth");
  if (n == "EXT_shader_texture_lod") return hasGLExtension("GL_EXT_shader_texture_lod");
  if (n == "EXT_texture_filter_anisotropic" || n == "WEBKIT_EXT_texture_filter_anisotropic" ||
      n == "MOZ_EXT_texture_filter_anisotropic")
    return hasGLExtension("GL_EXT_texture_filter_anisotropic");
  return false;
}

static void getExtension(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  std::string n = str(iso, a[0]);
  WebGL* g0 = G(a);
  if (!g0 || !webglExtensionSupported(n)) {
    a.GetReturnValue().SetNull();
    return;
  }
  auto data = v8::Integer::New(iso, g0->canvas->id);  // extension functions act on this context
  auto o = v8::Object::New(iso);
  auto setc = [&](const char* k, uint32_t v) {
    o->Set(ctx, v8str(iso, k), v8::Integer::NewFromUnsigned(iso, v)).Check();
  };
  if (n == "OES_texture_float" || n == "OES_texture_float_linear" || n == "OES_texture_half_float_linear" ||
      n == "OES_element_index_uint" || n == "EXT_frag_depth" || n == "EXT_shader_texture_lod") {
  } else if (n == "OES_texture_half_float") {
    setc("HALF_FLOAT_OES", 0x8D61);
  } else if (n == "WEBGL_depth_texture") {
    setc("UNSIGNED_INT_24_8_WEBGL", 0x84FA);
  } else if (n == "OES_standard_derivatives") {
    setc("FRAGMENT_SHADER_DERIVATIVE_HINT_OES", 0x8B8B);
  } else if (n == "EXT_texture_filter_anisotropic" || n == "WEBKIT_EXT_texture_filter_anisotropic" ||
             n == "MOZ_EXT_texture_filter_anisotropic") {
    setc("TEXTURE_MAX_ANISOTROPY_EXT", 0x84FE);
    setc("MAX_TEXTURE_MAX_ANISOTROPY_EXT", 0x84FF);
  } else if (n == "ANGLE_instanced_arrays") {
    setc("VERTEX_ATTRIB_ARRAY_DIVISOR_ANGLE", 0x88FE);
    setFn(
        iso, o, "drawArraysInstancedANGLE",
        [](const FunctionCallbackInfo<Value>& a) {
          CTX;
          auto g = G(a);
          if (!g) return;
          if (!checkDrawArrays(g, I(1), I(2), I(3))) return;
          pageUniforms(programValues(g->program));
          lazyClear(g);
          glDrawArraysInstanced(U(0), I(1), I(2), I(3));
          drew(g);
        },
        data);
    setFn(
        iso, o, "drawElementsInstancedANGLE",
        [](const FunctionCallbackInfo<Value>& a) {
          CTX;
          auto g = G(a);
          if (!g) return;
          int64_t off = offsetOf(num(ctx, a[3]));
          if (!checkDrawElements(g, I(1), U(2), off, I(4))) return;
          pageUniforms(programValues(g->program));
          lazyClear(g);
          glDrawElementsInstanced(U(0), I(1), U(2), (const void*)(intptr_t)off, I(4));
          drew(g);
        },
        data);
    setFn(
        iso, o, "vertexAttribDivisorANGLE",
        [](const FunctionCallbackInfo<Value>& a) {
          CTX;
          auto g = G(a);
          if (!g) return;
          GLuint i = U(0);
          if (i >= (GLuint)kMaxAttribs) {
            setErr(g, GL_INVALID_VALUE);
            return;
          }
          g->attribs[i].divisor = U(1);
          glVertexAttribDivisor(i, U(1));
        },
        data);
  } else {
    a.GetReturnValue().SetNull();
    return;
  }
  a.GetReturnValue().Set(o);
}

static Local<Value> intArray(v8::Isolate* iso, const GLint* v, int n) {
  auto ab = v8::ArrayBuffer::New(iso, n * 4);
  memcpy(abData(ab), v, n * 4);
  return v8::Int32Array::New(ab, 0, n);
}

static Local<Value> floatArray(v8::Isolate* iso, const GLfloat* v, int n) {
  auto ab = v8::ArrayBuffer::New(iso, n * 4);
  memcpy(abData(ab), v, n * 4);
  return v8::Float32Array::New(ab, 0, n);
}

// The values WebGL 1 defines for getParameter, each with its WebGL result type; anything else is
// INVALID_ENUM and null (GL is never asked for a name whose result size is not known here).
static void getParameter(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTX;
  auto g = G(a);
  if (!g) return;
  GLenum p = U(0);
  auto ret = a.GetReturnValue();
  switch (p) {
    case GL_VERSION: ret.Set(v8str(iso, "WebGL 1.0 (OpenGL ES 2.0 Chromium)")); return;
    case GL_SHADING_LANGUAGE_VERSION: ret.Set(v8str(iso, "WebGL GLSL ES 1.0 (OpenGL ES GLSL ES 1.0 Chromium)")); return;
    case GL_VENDOR: ret.Set(v8str(iso, "WebKit")); return;
    case GL_RENDERER: ret.Set(v8str(iso, "WebKit WebGL")); return;
    case 0x9240: ret.Set(g->flipY); return;        // UNPACK_FLIP_Y_WEBGL
    case 0x9241: ret.Set(g->premultiply); return;  // UNPACK_PREMULTIPLY_ALPHA_WEBGL
    case 0x9243: ret.Set(0x9244); return;          // UNPACK_COLORSPACE_CONVERSION_WEBGL: BROWSER_DEFAULT_WEBGL
    case GL_VIEWPORT:
    case GL_SCISSOR_BOX:
    case GL_MAX_VIEWPORT_DIMS: {
      GLint v[4] = {0};
      glGetIntegerv(p, v);
      ret.Set(intArray(iso, v, p == GL_MAX_VIEWPORT_DIMS ? 2 : 4));
      return;
    }
    case GL_ALIASED_LINE_WIDTH_RANGE:
    case GL_ALIASED_POINT_SIZE_RANGE:
    case GL_DEPTH_RANGE:
    case GL_COLOR_CLEAR_VALUE:
    case GL_BLEND_COLOR: {
      GLfloat v[4] = {0};
      glGetFloatv(p, v);
      ret.Set(floatArray(iso, v, (p == GL_COLOR_CLEAR_VALUE || p == GL_BLEND_COLOR) ? 4 : 2));
      return;
    }
    case GL_COLOR_WRITEMASK: {
      auto arr = v8::Array::New(iso, 4);
      for (int i = 0; i < 4; i++) arr->Set(ctx, i, v8::Boolean::New(iso, g->colorMask[i])).Check();
      ret.Set(arr);
      return;
    }
    case GL_COMPRESSED_TEXTURE_FORMATS: {  // no compressed formats are offered
      ret.Set(v8::Uint32Array::New(v8::ArrayBuffer::New(iso, 0), 0, 0));
      return;
    }
    case 0x84FF: {  // MAX_TEXTURE_MAX_ANISOTROPY_EXT
      if (!hasGLExtension("GL_EXT_texture_filter_anisotropic")) break;
      GLfloat f = 0;
      glGetFloatv(p, &f);
      ret.Set(f);
      return;
    }
    case GL_LINE_WIDTH:
    case GL_DEPTH_CLEAR_VALUE:
    case GL_POLYGON_OFFSET_FACTOR:
    case GL_POLYGON_OFFSET_UNITS:
    case GL_SAMPLE_COVERAGE_VALUE: {
      GLfloat f = 0;
      glGetFloatv(p, &f);
      ret.Set(f);
      return;
    }
    case GL_BLEND:
    case GL_CULL_FACE:
    case GL_DEPTH_TEST:
    case GL_STENCIL_TEST:
    case GL_SCISSOR_TEST:
    case GL_DITHER:
    case GL_POLYGON_OFFSET_FILL:
    case GL_SAMPLE_ALPHA_TO_COVERAGE:
    case GL_SAMPLE_COVERAGE:
    case GL_SAMPLE_COVERAGE_INVERT:
    case GL_DEPTH_WRITEMASK: {
      GLboolean b = 0;
      glGetBooleanv(p, &b);
      ret.Set((bool)b);
      return;
    }
    case GL_STENCIL_VALUE_MASK:
    case GL_STENCIL_WRITEMASK:
    case GL_STENCIL_BACK_VALUE_MASK:
    case GL_STENCIL_BACK_WRITEMASK: {
      GLint v = 0;
      glGetIntegerv(p, &v);
      ret.Set((uint32_t)v);
      return;
    }
    case GL_MAX_VERTEX_ATTRIBS: {
      GLint v = 0;
      glGetIntegerv(p, &v);
      ret.Set(v < kMaxAttribs ? v : kMaxAttribs);
      return;
    }
    case GL_ACTIVE_TEXTURE:
    case GL_ALPHA_BITS:
    case GL_RED_BITS:
    case GL_GREEN_BITS:
    case GL_BLUE_BITS:
    case GL_DEPTH_BITS:
    case GL_STENCIL_BITS:
    case GL_BLEND_DST_ALPHA:
    case GL_BLEND_DST_RGB:
    case GL_BLEND_EQUATION_ALPHA:
    case GL_BLEND_EQUATION_RGB:
    case GL_BLEND_SRC_ALPHA:
    case GL_BLEND_SRC_RGB:
    case GL_CULL_FACE_MODE:
    case GL_DEPTH_FUNC:
    case GL_FRONT_FACE:
    case GL_GENERATE_MIPMAP_HINT:
    case GL_IMPLEMENTATION_COLOR_READ_FORMAT:
    case GL_IMPLEMENTATION_COLOR_READ_TYPE:
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS:
    case GL_MAX_CUBE_MAP_TEXTURE_SIZE:
    case GL_MAX_FRAGMENT_UNIFORM_VECTORS:
    case GL_MAX_RENDERBUFFER_SIZE:
    case GL_MAX_TEXTURE_IMAGE_UNITS:
    case GL_MAX_TEXTURE_SIZE:
    case GL_MAX_VARYING_VECTORS:
    case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS:
    case GL_MAX_VERTEX_UNIFORM_VECTORS:
    case GL_PACK_ALIGNMENT:
    case GL_UNPACK_ALIGNMENT:
    case GL_SAMPLE_BUFFERS:
    case GL_SAMPLES:
    case GL_STENCIL_BACK_FAIL:
    case GL_STENCIL_BACK_FUNC:
    case GL_STENCIL_BACK_PASS_DEPTH_FAIL:
    case GL_STENCIL_BACK_PASS_DEPTH_PASS:
    case GL_STENCIL_BACK_REF:
    case GL_STENCIL_CLEAR_VALUE:
    case GL_STENCIL_FAIL:
    case GL_STENCIL_FUNC:
    case GL_STENCIL_PASS_DEPTH_FAIL:
    case GL_STENCIL_PASS_DEPTH_PASS:
    case GL_STENCIL_REF:
    case GL_SUBPIXEL_BITS:
    case 0x8B8B /*FRAGMENT_SHADER_DERIVATIVE_HINT_OES*/: {
      GLint v = 0;
      glGetIntegerv(p, &v);
      ret.Set(v);
      return;
    }
    // bindings are objects in WebGL; the page keeps its own (three.js does not ask)
    case GL_ARRAY_BUFFER_BINDING:
    case GL_ELEMENT_ARRAY_BUFFER_BINDING:
    case GL_CURRENT_PROGRAM:
    case GL_FRAMEBUFFER_BINDING:
    case GL_RENDERBUFFER_BINDING:
    case GL_TEXTURE_BINDING_2D:
    case GL_TEXTURE_BINDING_CUBE_MAP: ret.SetNull(); return;
    default: break;
  }
  setErr(g, GL_INVALID_ENUM);
  ret.SetNull();
}

static void getProgramInfoLog(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  char log[4096] = {0};
  glGetProgramInfoLog(unwrap(a[0]), sizeof log, nullptr, log);
  a.GetReturnValue().Set(v8str(a.GetIsolate(), log));
}

static void getProgramParameter(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  GLint v = 0;
  GLenum p = U(1);
  glGetProgramiv(unwrap(a[0]), p, &v);
  if (p == GL_LINK_STATUS || p == GL_DELETE_STATUS || p == GL_VALIDATE_STATUS)
    a.GetReturnValue().Set((bool)v);
  else
    a.GetReturnValue().Set(v);
}

static void getShaderInfoLog(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  char log[4096] = {0};
  if (shaderCompiled(unwrap(a[0]))) glGetShaderInfoLog(unwrap(a[0]), sizeof log, nullptr, log);
  a.GetReturnValue().Set(v8str(a.GetIsolate(), log));
}

static void getShaderParameter(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  GLint v = 0;
  GLenum p = U(1);
  if (p == GL_COMPILE_STATUS && !shaderCompiled(unwrap(a[0]))) {
    a.GetReturnValue().Set(true);
    return;
  }
  glGetShaderiv(unwrap(a[0]), p, &v);
  if (p == GL_COMPILE_STATUS || p == GL_DELETE_STATUS)
    a.GetReturnValue().Set((bool)v);
  else
    a.GetReturnValue().Set(v);
}

static void getShaderPrecisionFormat(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTX;
  if (!G(a)) return;
  GLint range[2] = {0, 0}, prec = 0;
  glGetShaderPrecisionFormat(U(0), U(1), range, &prec);
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "rangeMin"), v8::Integer::New(iso, range[0])).Check();
  o->Set(ctx, v8str(iso, "rangeMax"), v8::Integer::New(iso, range[1])).Check();
  o->Set(ctx, v8str(iso, "precision"), v8::Integer::New(iso, prec)).Check();
  a.GetReturnValue().Set(o);
}

static void getShaderSource(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  auto s = shaderSourceOf(unwrap(a[0]));
  if (s)
    a.GetReturnValue().Set(v8str(a.GetIsolate(), s->c_str()));
  else
    a.GetReturnValue().SetEmptyString();
}

static void getUniformLocation(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  GLint l = glGetUniformLocation(unwrap(a[0]), str(a.GetIsolate(), a[1]).c_str());
  if (l < 0) {
    a.GetReturnValue().SetNull();
    return;
  }
  auto o = wrap(a.GetIsolate(), 0, K_LOCATION);
  o->SetInternalField(0, v8::Integer::New(a.GetIsolate(), l));
  a.GetReturnValue().Set(o);
}

static void isContextLost(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(false); }

static void isEnabled(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  a.GetReturnValue().Set((bool)glIsEnabled(U(0)));
}

static void getSupportedExtensions(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTX;
  if (!G(a)) return;
  const char* names[] = {"ANGLE_instanced_arrays", "EXT_frag_depth", "EXT_shader_texture_lod",
      "EXT_texture_filter_anisotropic", "OES_element_index_uint", "OES_standard_derivatives", "OES_texture_float",
      "OES_texture_float_linear", "OES_texture_half_float", "OES_texture_half_float_linear", "WEBGL_depth_texture"};
  auto arr = v8::Array::New(iso);
  uint32_t k = 0;
  for (auto n : names)
    if (webglExtensionSupported(n)) arr->Set(ctx, k++, v8str(iso, n)).Check();
  a.GetReturnValue().Set(arr);
}

FnList queryFns() {
  return {
#define X(n) {#n, n},
      X(getActiveAttrib) X(getActiveUniform) X(getAttribLocation) X(getError) X(getExtension) X(getParameter)
          X(getProgramInfoLog) X(getProgramParameter) X(getShaderInfoLog) X(getShaderParameter)
              X(getShaderPrecisionFormat) X(getShaderSource) X(getSupportedExtensions) X(getUniformLocation)
                  X(isContextLost) X(isEnabled)
#undef X
  };
}

}  // namespace rt::webgl
