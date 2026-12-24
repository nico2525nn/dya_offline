// SPDX-License-Identifier: GPL-3.0-or-later
// What a start can do ahead on other threads, from what the last one needed: compiled scripts
// (codecache.cc) and decoded pictures (pictures.cc). It outlives an update of the app (in its
// code cache directory it would not): whether a part of it is still good is for whoever reads it to say, and nothing
// depends on it being there.
#pragma once
#include <functional>
#include <string>

#include "rt.h"

namespace rt {

// early.cc
bool earlyBegin(const std::string& dir);  // JS thread, when a page starts; false: the last start did not end well
const std::string& earlyDir();            // "": keep nothing (the last start did not get through with it)
void earlyDone();                         // the page has loaded: what was kept is good
// On one of a few threads, in order; they end when there is nothing to do. urgent: the JS thread will soon wait for it.
void earlyRun(std::function<void()> job, bool urgent = false);
uint64_t hashBytes(const void* data, size_t n, uint64_t seed = 0);

// A whole file, read only; empty when it cannot be read.
class Mapped {
 public:
  Mapped() = default;
  explicit Mapped(const std::string& path, bool readNow = true);
  ~Mapped();

  Mapped(Mapped&& o) noexcept { *this = std::move(o); }

  Mapped& operator=(Mapped&& o) noexcept;

  const uint8_t* data() const { return p_; }

  size_t size() const { return n_; }

 private:
  const uint8_t* p_ = nullptr;
  size_t n_ = 0;
};

bool writeWhole(const std::string& path, const std::string& head, const void* data, size_t n);  // all of it or nothing

void gfxInitDisplay();  // gfx.cc: loads the GL driver; any thread, before gfxInitContext

// codecache.cc: V8's compiled code of the scripts, functions included that had been called when it was made
void codeBegin(v8::Isolate* iso);  // starts reading back what is kept
v8::MaybeLocal<v8::Script> codeCompile(v8::Local<v8::Context> ctx, v8::Local<v8::String> src, const std::string& name);
// Keeps the code of the scripts for which nothing is kept, one script a call, as it takes the JS thread some ms
// (true: there is more to do). more: all scripts at once, also those that have run more functions since.
bool codeKeep(v8::Isolate* iso, bool more);
void codeReset();

// pictures.cc
void picturesInit(JNIEnv* e);                            // JNI_OnLoad
void picturesBegin(const std::string& gameDir);          // starts decoding the pictures the last page asked for
void pictureAsk(int id, const uint8_t* data, size_t n);  // decodes; the answer comes through Host.imageReady
std::unique_ptr<Image> pictureTake(int id, int page);    // JS thread, after imageReady; null: broken
void pictureAskFile(int id, const std::string& file);    // the same for a stored game file
bool pictureAgain(Image* img);                           // decodes img->from, now
void picturesKeep();                                     // the page has loaded: remembers what it asked for
void picturesReset();                                    // the page ends

// programs.cc: compiled shader programs, in a directory that stays when the app is updated
void programsBegin(const std::string& dir, bool use);  // use: what is kept there
void programsKeep();                                   // JS thread: writes what is new; takes some ms
// JS thread: those taken so far have drawn frames; all: the page is being left, so perhaps those of a match too
void programsWell(bool all);
void programsReset();
// Loads what is kept of a program of the runtime itself; false: it is to be compiled, and kept.
bool programTake(GLuint program, uint64_t key);

}  // namespace rt
