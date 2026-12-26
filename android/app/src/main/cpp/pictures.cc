// SPDX-License-Identifier: GPL-3.0-or-later
// Decoding the page's images. What the last page asked for before it had loaded is decoded from the start on,
// before the page asks; it gets such a picture only when its bytes are the very same.
#include <android/bitmap.h>
#include <android/data_space.h>
#include <android/imagedecoder.h>
#include <dirent.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <set>

#include "early.h"
#include "pixels.h"
#include "runtime.h"
#include "measure.h"

namespace rt {

namespace {

// Where the bytes of a picture are: a stored file, or part of one (the textures inside a model).
struct Place {
  std::string file;
  size_t at = 0, size = 0;
  bool premul = false;  // drawn on 2D canvases only, which take it premultiplied
};

struct Ahead {
  Place place;
  Mapped file;
  const uint8_t* data = nullptr;
  bool done = false;                                  // under gLock from here
  std::unique_ptr<Image> image;                       // null: broken, or given away
  std::function<void(std::unique_ptr<Image>)> asked;  // the page waits for it
};

struct Asked {  // not decoded ahead: where it came from is found out when the page has loaded
  int id;
  std::shared_ptr<const std::vector<uint8_t>> bytes;
};

std::mutex gLock;
jclass gHostClass = nullptr;
int gPage = 1;  // results for an earlier page are dropped
std::vector<std::shared_ptr<Ahead>> gAhead;
std::map<int, std::unique_ptr<Image>> gReady;
std::string gGameDir;
// JS thread
std::map<int, Place> gUsed;  // by image id
std::vector<Asked> gAsked;
bool gKept = false;
size_t gPlanned = 0;

// ---------------------------------------------------------------- decoders

// The platform's decoders behind the NDK's interface (Android 11+): the ones BitmapFactory uses, without a
// Bitmap to copy from.
struct Ndk {  // looked up by name: the app also runs on older systems
  int (*create)(const void*, size_t, AImageDecoder**);
  void (*destroy)(AImageDecoder*);
  const AImageDecoderHeaderInfo* (*info)(const AImageDecoder*);
  int32_t (*width)(const AImageDecoderHeaderInfo*);
  int32_t (*height)(const AImageDecoderHeaderInfo*);
  int (*format)(AImageDecoder*, int32_t);
  int (*unpremultiplied)(AImageDecoder*, bool);
  int (*dataSpace)(AImageDecoder*, int32_t);
  int (*decode)(AImageDecoder*, void*, size_t, size_t);
  bool ok = false;

  Ndk() {
    void* lib = dlopen("libjnigraphics.so", RTLD_NOW);
    auto get = [&](auto& f, const char* name) {
      return (f = (std::remove_reference_t<decltype(f)>)dlsym(lib, name)) != nullptr;
    };
    ok = lib && get(create, "AImageDecoder_createFromBuffer") && get(destroy, "AImageDecoder_delete") &&
         get(info, "AImageDecoder_getHeaderInfo") && get(width, "AImageDecoderHeaderInfo_getWidth") &&
         get(height, "AImageDecoderHeaderInfo_getHeight") && get(format, "AImageDecoder_setAndroidBitmapFormat") &&
         get(unpremultiplied, "AImageDecoder_setUnpremultipliedRequired") &&
         get(dataSpace, "AImageDecoder_setDataSpace") && get(decode, "AImageDecoder_decodeImage");
  }
};

std::unique_ptr<Image> decodeNdk(const Ndk& n, const uint8_t* data, size_t size) {
  AImageDecoder* d = nullptr;
  if (n.create(data, size, &d) != 0) return nullptr;
  auto img = std::make_unique<Image>();
  const AImageDecoderHeaderInfo* h = n.info(d);
  img->w = n.width(h);
  img->h = n.height(h);
  bool ok = img->w > 0 && img->h > 0 && n.format(d, ANDROID_BITMAP_FORMAT_RGBA_8888) == 0 &&
            n.unpremultiplied(d, true) == 0 && n.dataSpace(d, ADATASPACE_SRGB) == 0;
  if (ok) {
    img->px.resize((size_t)img->w * img->h * 4);
    ok = n.decode(d, img->px.data(), (size_t)img->w * 4, img->px.size()) == 0;
  }
  n.destroy(d);
  return ok ? std::move(img) : nullptr;
}

std::unique_ptr<Image> decodeJava(JNIEnv* e, jclass host, const uint8_t* data, size_t size) {
  jmethodID m = e->GetStaticMethodID(host, "decodeRgba", "([B)Landroid/graphics/Bitmap;");
  jbyteArray b = size <= INT32_MAX ? e->NewByteArray((jsize)size) : nullptr;
  if (javaThrew(e, "NewByteArray") || !b) return nullptr;
  e->SetByteArrayRegion(b, 0, (jsize)size, (const jbyte*)data);
  jobject bitmap = e->CallStaticObjectMethod(host, m, b);
  e->DeleteLocalRef(b);
  if (javaThrew(e, "decodeRgba") || !bitmap) return nullptr;
  std::unique_ptr<Image> img;
  AndroidBitmapInfo info;
  void* px = nullptr;
  if (AndroidBitmap_getInfo(e, bitmap, &info) == 0 && info.format == ANDROID_BITMAP_FORMAT_RGBA_8888 &&
      AndroidBitmap_lockPixels(e, bitmap, &px) == 0) {
    img = std::make_unique<Image>();
    img->w = (int)info.width;
    img->h = (int)info.height;
    size_t row = (size_t)img->w * 4;
    img->px.resize(row * img->h);
    for (int y = 0; y < img->h; y++) memcpy(&img->px[y * row], (uint8_t*)px + (size_t)y * info.stride, row);
    AndroidBitmap_unlockPixels(e, bitmap);
  }
  e->CallVoidMethod(bitmap, e->GetMethodID(e->GetObjectClass(bitmap), "recycle", "()V"));
  e->DeleteLocalRef(bitmap);
  return img;
}

// The page's Host for a thread that is not the JS thread's.
struct Java {
  JavaVM* vm = nullptr;
  JNIEnv* e = nullptr;
  bool attached = false;

  explicit Java(JavaVM* v) : vm(v) {
    if (vm->GetEnv((void**)&e, JNI_VERSION_1_6) == JNI_OK) return;
    JavaVMAttachArgs a = {JNI_VERSION_1_6, "dya-early", nullptr};
    attached = vm->AttachCurrentThread(&e, &a) == JNI_OK;
  }

  ~Java() {
    if (attached) vm->DetachCurrentThread();
  }
};

struct HostRef {
  JavaVM* vm;
  jobject host;

  HostRef() : vm(gRt->vm), host(env()->NewGlobalRef(gRt->host)) {}

  ~HostRef() { Java(vm).e->DeleteGlobalRef(host); }
};

std::unique_ptr<Image> decode(JavaVM* vm, const uint8_t* data, size_t size) {
  static const Ndk ndk;
  if (ndk.ok) return decodeNdk(ndk, data, size);
  return decodeJava(Java(vm).e, gHostClass, data, size);
}

Encoded partOf(const Place& p) { return {p.file, p.at, p.size, nullptr}; }

void ready(const HostRef& h, int id, int page, std::unique_ptr<Image> img) {
  {
    std::lock_guard<std::mutex> l(gLock);
    if (page != gPage) return;
    gReady[id] = std::move(img);
  }
  Java j(h.vm);
  jclass c = j.e->GetObjectClass(h.host);
  j.e->CallVoidMethod(h.host, j.e->GetMethodID(c, "imageReady", "(II)V"), (jint)id, (jint)page);
  javaThrew(j.e, "imageReady");
  j.e->DeleteLocalRef(c);
}

std::unique_ptr<Image> decodeFrom(JavaVM* vm, const std::string& gameDir, const Encoded& from) {
  Mapped file;
  if (!from.bytes) file = Mapped(gameDir + "/" + from.file);
  const uint8_t* data = from.bytes ? from.bytes->data() : file.data();
  if (!from.size || (!from.bytes && (from.at > file.size() || from.size > file.size() - from.at))) return nullptr;
  auto img = decode(vm, data + from.at, from.size);
  if (img) img->from = from;
  return img;
}

// The stadium, and so its textures, depends on the hour: one list for each, the latest for an hour without one.
std::string listOf(int hour) { return earlyDir() + "/pictures" + (hour < 0 ? "" : "-" + std::to_string(hour)); }

int hourNow() {
  time_t t = time(nullptr);
  tm l;
  localtime_r(&t, &l);
  return l.tm_hour;
}

}  // namespace

// ---------------------------------------------------------------- ahead of the page

void picturesInit(JNIEnv* e) {
  jclass c = e->FindClass("jp/dya/offline/rt/Host");
  gHostClass = (jclass)e->NewGlobalRef(c);
  e->DeleteLocalRef(c);
}

void picturesBegin(const std::string& gameDir) {
  gGameDir = gameDir;
  if (earlyDir().empty()) return;
  Mapped list(listOf(hourNow()));
  if (!list.size()) list = Mapped(listOf(-1));
  // lines "offset size premultiplied file"; the runtime wrote them itself, and only places inside the game's files
  // count
  std::string text((const char*)list.data(), list.size());
  for (size_t at = 0, end; (end = text.find('\n', at)) != std::string::npos; at = end + 1) {
    std::string line = text.substr(at, end - at);
    auto a = std::make_shared<Ahead>();
    int used = 0, premul = 0;
    if (sscanf(line.c_str(), "%zu %zu %d %n", &a->place.at, &a->place.size, &premul, &used) < 3 || !used) continue;
    a->place.premul = premul != 0;
    a->place.file = line.substr(used);
    if (a->place.file.find("..") != std::string::npos) continue;
    a->file = Mapped(gGameDir + "/" + a->place.file, false);
    if (a->file.size() < a->place.size || a->place.at > a->file.size() - a->place.size) continue;
    a->data = a->file.data() + a->place.at;
    {
      std::lock_guard<std::mutex> l(gLock);
      gAhead.push_back(a);
    }
    earlyRun([a, vm = gRt->vm] {
      bootMark("decode ahead", a->place.file.c_str());
      auto img = decode(vm, a->data, a->place.size);
      if (img) img->from = partOf(a->place);
      if (img && a->place.premul) {
        for (int y = 0; y < img->h; y++) {
          uint8_t* row = &img->px[(size_t)y * img->w * 4];
          convertRow(row, img->w, true, PX_RGBA, row);
        }
        img->premultiplied = true;
      }
      bootMark("decoded ahead", a->place.file.c_str());
      std::function<void(std::unique_ptr<Image>)> asked;
      {
        std::lock_guard<std::mutex> l(gLock);
        a->done = true;
        asked.swap(a->asked);
        if (!asked) a->image = std::move(img);
      }
      if (asked) asked(std::move(img));
    });
  }
  gPlanned = gAhead.size();
}

// file: where the bytes are from, "": not known
static void ask(int id, const uint8_t* data, size_t n, const std::string& file) {
  settleLater();
  auto host = std::make_shared<HostRef>();
  std::unique_ptr<Image> img;
  bool found = false, done = false;
  int page;
  {
    std::lock_guard<std::mutex> l(gLock);
    page = gPage;
    for (auto it = gAhead.begin(); it != gAhead.end() && !found; ++it) {
      auto a = *it;
      if (a->place.size != n || memcmp(a->data, data, n) != 0) continue;
      found = true;
      done = a->done;
      gUsed[id] = a->place;
      if (done)
        img = std::move(a->image);
      else
        a->asked = [host, id, page](std::unique_ptr<Image> i) { ready(*host, id, page, std::move(i)); };
      gAhead.erase(it);                 // for this one; the same image again is decoded again
      if (done && !img) found = false;  // broken there: decoded once more, in the ordinary way
      break;
    }
  }
  if (found) {
    if (done) ready(*host, id, page, std::move(img));
    return;
  }
  auto from = std::make_shared<Encoded>();
  if (!file.empty()) {
    *from = {file, 0, n, nullptr};
    if (n && !gKept && !earlyDir().empty()) gUsed[id] = {file, 0, n};
  } else {
    from->size = n;
    from->bytes = std::make_shared<std::vector<uint8_t>>(data, data + n);
    if (!gKept && !earlyDir().empty()) gAsked.push_back({id, from->bytes});
  }
  earlyRun(
      [host, id, page, from, dir = gGameDir] {
        bootMark("decode");
        ready(*host, id, page, decodeFrom(host->vm, dir, *from));
        bootMark("decoded");
      },
      true);
}

void pictureAsk(int id, const uint8_t* data, size_t n) { ask(id, data, n, ""); }

void pictureAskFile(int id, const std::string& file) {
  Mapped m;
  if (file.find("..") == std::string::npos) m = Mapped(gGameDir + "/" + file);
  ask(id, m.data(), m.size(), file);  // of no size: broken
}

bool pictureAgain(Image* img) {
  auto again = decodeFrom(gRt->vm, gGameDir, img->from);
  if (!again || again->w != img->w || again->h != img->h) return false;
  img->px = std::move(again->px);
  img->premultiplied = false;
  return true;
}

std::unique_ptr<Image> pictureTake(int id, int page) {
  std::lock_guard<std::mutex> l(gLock);
  auto it = page == gPage ? gReady.find(id) : gReady.end();
  if (it == gReady.end()) return nullptr;
  auto img = std::move(it->second);
  gReady.erase(it);
  return img;
}

// ---------------------------------------------------------------- for the next time

void picturesKeep() {
  if (gKept) return;
  gKept = true;
  bool asPlanned = gAsked.empty() && gUsed.size() == gPlanned;
  std::set<int> premul;
  for (auto& i : gRt->images)
    if (i.second->premulTex && !i.second->raw) premul.insert(i.first);
  for (auto& u : gUsed) {
    if (premul.count(u.first) != u.second.premul) asPlanned = false;
    u.second.premul = premul.count(u.first) > 0;
  }
  {
    std::lock_guard<std::mutex> l(gLock);
    gAhead.clear();
  }
  int hour = hourNow();
  if (earlyDir().empty() || (asPlanned && access(listOf(hour).c_str(), F_OK) == 0)) {
    gAsked.clear();
    return;
  }
  earlyRun(
      [used = std::move(gUsed), asked = std::move(gAsked), premul = std::move(premul), dir = gGameDir, hour]() mutable {
        for (const char* sub : {"", "images/"}) {
          DIR* d = asked.empty() ? nullptr : opendir((dir + "/" + sub).c_str());
          while (dirent* f = d ? readdir(d) : nullptr) {
            std::string file = std::string(sub) + f->d_name;
            Mapped m(dir + "/" + file);
            for (size_t i = 0; m.size() && i < asked.size(); i++) {
              auto& b = *asked[i].bytes;
              auto p = (const uint8_t*)(b.empty() ? nullptr : memmem(m.data(), m.size(), b.data(), b.size()));
              if (!p) continue;
              used[asked[i].id] = {file, (size_t)(p - m.data()), b.size(), premul.count(asked[i].id) > 0};
              asked.erase(asked.begin() + i--);
            }
          }
          if (d) closedir(d);
        }
        // the largest first: they decide when all are done
        std::vector<Place> places;
        for (auto& u : used) places.push_back(u.second);
        std::sort(places.begin(), places.end(), [](const Place& a, const Place& b) { return a.size > b.size; });
        std::string text;
        for (auto& p : places)
          text += std::to_string(p.at) + " " + std::to_string(p.size) + (p.premul ? " 1 " : " 0 ") + p.file + "\n";
        writeWhole(listOf(hour), text, "", 0);
        writeWhole(listOf(-1), text, "", 0);
      });
  gUsed.clear();
  gAsked.clear();
}

void picturesReset() {
  {
    std::lock_guard<std::mutex> l(gLock);
    gPage++;
    gAhead.clear();
    gReady.clear();
  }
  gUsed.clear();
  gAsked.clear();
  gKept = false;
  gPlanned = 0;
}

}  // namespace rt
