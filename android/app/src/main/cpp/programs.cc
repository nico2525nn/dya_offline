// SPDX-License-Identifier: GPL-3.0-or-later
// Shader programs, kept as the driver's binaries. Compiling the four a match begins with holds its first frame up by
// 70 to 100 ms, and the runtime's own a start by 20 to 50. Android's own cache of compiled shaders goes with every
// update of the app, and asking it still takes some ms. So a page's shader is not compiled before a program is linked
// with it, and not at all when the driver takes the binary that was kept of that program.
#include <fcntl.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <thread>

#include "early.h"
#include "gl_state.h"

namespace rt {
namespace webgl {

struct Shader {
  GLenum type;
  std::shared_ptr<const std::string> source, asked;  // as the page has set it, and as it was to be compiled
  bool ask = false;                                  // still to be compiled
  bool kept = false;                                 // not compiled: a program of it came from the file
};

struct Program {
  std::map<GLuint, std::shared_ptr<Shader>> shaders;
  std::string attribs;
  uint64_t key = 0;  // of a program linked here, whose binary is not kept yet
};

struct Binary {
  uint32_t format;
  bool used;
  std::string data;
};

struct Head {
  char magic[8];
  uint64_t driver, body;  // hashes
};

struct Entry {
  uint64_t key;
  uint32_t format, size;
};

constexpr char kMagic[] = "DYAPROG1";
constexpr size_t kMost = 4 << 20;  // bytes in the file

static std::string gFile;

// There while programs from the file are new to this process: if the driver takes one and crashes with it, the next
// start finds this and does without the file.
static std::string trying() { return gFile + "-trying"; }

// The driver of each such crash since kept programs last worked. After the third one with the same driver it is not
// given any: made again each time, they would end every other start. (Not after fewer: an app that is swiped away while
// it starts looks the same.)
static std::string crashes() { return gFile + "-crashes"; }

constexpr size_t kCrashes = 3;

static bool gTrying = false, gUsed = false;
static std::thread::id gThread;  // the JS thread: on another one the names are another context's
static bool gRead = false, gNew = false;
static uint64_t gDriver = 0;  // 0: it gives no binaries
static std::map<GLuint, std::shared_ptr<Shader>> gShaders;
static std::map<GLuint, Program> gProgs;
static std::map<uint64_t, Binary> gKept;

// The driver may change with Android itself, under the same version of its own.
static uint64_t systemBuild(uint64_t seed) {
  const prop_info* p = __system_property_find("ro.build.fingerprint");
  if (!p) return seed;
  __system_property_read_callback(  // (longer than PROP_VALUE_MAX on some devices)
      p,
      [](void* h, const char*, const char* value, uint32_t) {
        *(uint64_t*)h = hashBytes(value, strlen(value), *(uint64_t*)h);
      },
      &seed);
  return seed;
}

static void readKept() {
  if (gRead) return;
  gRead = true;
  gDriver = 0;
  GLint formats = 0;
  glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
  if (formats < 1 || gFile.empty()) return;
  for (GLenum s : {GL_VENDOR, GL_RENDERER, GL_VERSION}) {
    const char* t = (const char*)glGetString(s);
    if (t) gDriver = hashBytes(t, strlen(t), gDriver);
  }
  gDriver = systemBuild(gDriver);
  {
    Mapped m(crashes());
    size_t same = 0;
    for (size_t i = 0; i + sizeof gDriver <= m.size(); i += sizeof gDriver)
      same += !memcmp(m.data() + i, &gDriver, sizeof gDriver);
    if (same >= kCrashes) {
      LOGW("programs are not kept: this driver crashes with them");
      gDriver = 0;
      return;
    }
  }
  Mapped m(gFile);
  Head h;
  if (m.size() < sizeof h) return;
  memcpy(&h, m.data(), sizeof h);
  const uint8_t *p = m.data() + sizeof h, *end = m.data() + m.size();
  if (memcmp(h.magic, kMagic, 8) || h.driver != gDriver || h.body != hashBytes(p, (size_t)(end - p))) return;
  for (Entry e; (size_t)(end - p) >= sizeof e; p += e.size) {
    memcpy(&e, p, sizeof e);
    p += sizeof e;
    if (e.size > (size_t)(end - p)) return;
    gKept[e.key] = {e.format, false, std::string((const char*)p, e.size)};
  }
}

static Shader* find(GLuint s) {
  auto it = gShaders.find(s);
  return it != gShaders.end() ? it->second.get() : nullptr;
}

static void compile(GLuint name, Shader& s) {
  if (!s.ask) return;
  s.ask = s.kept = false;
  const char* p = s.asked->c_str();
  glShaderSource(name, 1, &p, nullptr);
  glCompileShader(name);
}

void shaderMade(GLuint s, GLenum type) {
  if (s) gShaders[s] = std::make_shared<Shader>(Shader{type});
}

void shaderSource(GLuint s, std::string source) {
  if (Shader* x = find(s)) x->source = std::make_shared<std::string>(std::move(source));
}

const std::string* shaderSourceOf(GLuint s) {
  Shader* x = find(s);
  return x ? x->source.get() : nullptr;
}

void shaderCompile(GLuint s) {
  Shader* x = find(s);
  if (!x) return;
  if (!x->source) x->source = std::make_shared<std::string>();
  x->asked = x->source;
  x->ask = true;
  x->kept = false;
}

bool shaderCompiled(GLuint s) {
  Shader* x = find(s);
  if (!x) return true;
  if (x->kept) return false;
  compile(s, *x);
  return true;
}

void shaderDeleted(GLuint s) { gShaders.erase(s); }

void programAttach(GLuint p, GLuint s) {
  auto it = gShaders.find(s);
  if (p && it != gShaders.end()) gProgs[p].shaders[s] = it->second;
}

void programDetach(GLuint p, GLuint s) {
  auto it = gProgs.find(p);
  if (it != gProgs.end()) it->second.shaders.erase(s);
}

void programAttrib(GLuint p, GLuint index, const std::string& name) {
  if (p) gProgs[p].attribs += std::to_string(index) + name + "\n";
}

static uint64_t keyOf(const Program& p) {
  uint64_t key = hashBytes(p.attribs.data(), p.attribs.size());
  std::vector<const Shader*> parts;
  for (auto& s : p.shaders) parts.push_back(s.second.get());
  std::sort(parts.begin(), parts.end(), [](auto a, auto b) { return a->type < b->type; });
  for (auto s : parts) {
    if (!s->asked) return 0;
    key = hashBytes(s->asked->data(), s->asked->size(), key ^ s->type);
  }
  return key | 1;
}

static bool take(GLuint n, uint64_t key) {
  auto k = gKept.find(key);
  if (k == gKept.end()) return false;
  GLint ok = 0;
  if (!gTrying) {
    int fd = open(trying().c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    gTrying = fd >= 0;
    if (gTrying) {
      if (write(fd, &gDriver, sizeof gDriver) < 0) LOGW("no note of the driver");
      close(fd);
    }
  }
  glProgramBinary(n, k->second.format, k->second.data.data(), (GLsizei)k->second.data.size());
  glGetProgramiv(n, GL_LINK_STATUS, &ok);
  if (ok) return k->second.used = gUsed = true;
  LOGI("a kept program is not taken");
  glGetError();
  gKept.erase(k);
  return false;
}

void programLink(GLuint n) {
  readKept();
  Program& p = gProgs[n];
  uint64_t key = gDriver ? keyOf(p) : 0;
  p.key = 0;
  if (take(n, key)) {
    for (auto& s : p.shaders) s.second->kept = s.second->ask;
    return;
  }
  for (auto& s : p.shaders) compile(s.first, *s.second);
  if (gDriver) glProgramParameteri(n, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
  glLinkProgram(n);
  p.key = key;
}

static void keep(GLuint n, Program& p) {
  if (!p.key) return;
  GLint ok = 0, size = 0;
  glGetProgramiv(n, GL_LINK_STATUS, &ok);
  if (ok) glGetProgramiv(n, GL_PROGRAM_BINARY_LENGTH, &size);
  if (size > 0) {
    std::string data((size_t)size, 0);
    GLenum format = 0;
    GLsizei got = 0;
    glGetProgramBinary(n, size, &got, &format, data.data());
    data.resize((size_t)std::max(got, 0));
    if (got > 0) {
      gKept[p.key] = {format, true, std::move(data)};
      gNew = true;
    }
  }
  p.key = 0;
}

void programDeleted(GLuint n) {
  auto it = gProgs.find(n);
  if (it == gProgs.end()) return;
  keep(n, it->second);
  gProgs.erase(it);
}

}  // namespace webgl

using namespace webgl;

bool programTake(GLuint n, uint64_t key) {
  if (std::this_thread::get_id() != gThread) return false;
  readKept();
  if (!gDriver) return false;
  if (take(n, key)) return true;
  glProgramParameteri(n, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
  gProgs[n].key = key;
  return false;
}

void programsBegin(const std::string& dir, bool use) {
  gThread = std::this_thread::get_id();
  gFile = dir.empty() ? "" : dir + "/programs";
  gTrying = gUsed = false;
  if (gFile.empty()) return;
  std::string driver;
  {
    Mapped m(trying());
    if (m.size() == sizeof gDriver) driver.assign((const char*)m.data(), m.size());
  }
  bool crashed = unlink(trying().c_str()) == 0;
  if (crashed) {
    LOGW("the kept programs were in use when the app ended: they are made again");
    int fd = open(crashes().c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd >= 0) {
      if (write(fd, driver.data(), driver.size()) < 0) LOGW("no note of the crash");
      close(fd);
    }
  }
  if (crashed || !use) unlink(gFile.c_str());
}

void programsWell(bool all) {
  if (gTrying) unlink(trying().c_str());
  if (all && gUsed) unlink(crashes().c_str());
  gTrying = false;
}

void programsReset() {
  programsWell(false);
  gShaders.clear();
  gProgs.clear();
  gKept.clear();
  gRead = gNew = false;
}

void programsKeep() {
  for (auto& p : gProgs) keep(p.first, p.second);
  if (!gNew) return;
  gNew = false;
  std::string body;
  for (bool used : {true, false})  // what this page did not use only while there is room
    for (auto& k : gKept) {
      if (k.second.used != used || body.size() + k.second.data.size() > (used ? kMost : kMost / 2)) continue;
      Entry e = {k.first, k.second.format, (uint32_t)k.second.data.size()};
      body.append((const char*)&e, sizeof e).append(k.second.data);
    }
  earlyRun([body = std::move(body), driver = gDriver, file = gFile] {
    Head h;
    memcpy(h.magic, kMagic, 8);
    h.driver = driver;
    h.body = hashBytes(body.data(), body.size());
    writeWhole(file, std::string((const char*)&h, sizeof h), body.data(), body.size());
  });
}

}  // namespace rt
