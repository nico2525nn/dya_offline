// SPDX-License-Identifier: GPL-3.0-or-later
// The Web Audio subset the game uses: one decoded buffer played in parts (start(when, offset,
// duration)) through a gain node to the destination. Decoding is done by the platform (MediaCodec,
// in Java); mixing happens here, in an AAudio callback.
#include <aaudio/AAudio.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#include "rt.h"

namespace rt {

struct PcmBuffer {
  int rate = 48000, channels = 2;
  std::vector<float> data;
  size_t frames = 0;
};

struct Voice {
  int id;
  std::shared_ptr<PcmBuffer> buf;
  double pos, end, step;
  float gain;
};

static std::mutex gMu;
static std::map<int, std::shared_ptr<PcmBuffer>> gBuffers;
static std::vector<Voice> gVoices;
static AAudioStream* gStream = nullptr;
static int gOutRate = 48000;
static int gNextVoice = 1;
static bool gPaused = false;

static aaudio_data_callback_result_t mix(AAudioStream*, void*, void* out, int32_t frames) {
  float* o = (float*)out;
  memset(o, 0, sizeof(float) * 2 * frames);
  std::unique_lock<std::mutex> lk(gMu, std::try_to_lock);
  if (!lk.owns_lock()) return AAUDIO_CALLBACK_RESULT_CONTINUE;
  for (auto& v : gVoices) {
    const PcmBuffer& b = *v.buf;
    const float* d = b.data.data();
    for (int32_t i = 0; i < frames && v.pos < v.end; i++) {
      size_t i0 = (size_t)v.pos;
      float t = (float)(v.pos - i0);
      size_t i1 = std::min(i0 + 1, b.frames - 1);
      float l, r;
      if (b.channels == 1) {
        l = r = d[i0] + (d[i1] - d[i0]) * t;
      } else {
        l = d[i0 * 2] + (d[i1 * 2] - d[i0 * 2]) * t;
        r = d[i0 * 2 + 1] + (d[i1 * 2 + 1] - d[i0 * 2 + 1]) * t;
      }
      o[i * 2] += l * v.gain;
      o[i * 2 + 1] += r * v.gain;
      v.pos += v.step;
    }
  }
  gVoices.erase(
      std::remove_if(gVoices.begin(), gVoices.end(), [](const Voice& v) { return v.pos >= v.end; }), gVoices.end());
  for (int32_t i = 0; i < frames * 2; i++) o[i] = std::max(-1.0f, std::min(1.0f, o[i]));  // the destination clips
  return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void errorCb(AAudioStream*, void*, aaudio_result_t err);
static std::atomic<bool> gReopen{false};

static void openStream() {
  if (gStream) return;
  AAudioStreamBuilder* b = nullptr;
  if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return;
  AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
  AAudioStreamBuilder_setChannelCount(b, 2);
  AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);
  AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
  AAudioStreamBuilder_setDataCallback(b, mix, nullptr);
  AAudioStreamBuilder_setErrorCallback(b, errorCb, nullptr);
  if (AAudioStreamBuilder_openStream(b, &gStream) != AAUDIO_OK) {
    gStream = nullptr;
    LOGW("AAudio open failed");
  }
  AAudioStreamBuilder_delete(b);
  if (gStream) {
    gOutRate = AAudioStream_getSampleRate(gStream);
    if (!gPaused) AAudioStream_requestStart(gStream);
  }
}

static void errorCb(AAudioStream*, void*, aaudio_result_t err) {
  // e.g. the output device changed; reopen from the JS thread on the next play
  LOGW("AAudio error %d", err);
  gReopen = true;
}

// Decodes started by one runtime are dropped when they finish after it ended (buffer ids restart).
std::atomic<int> gAudioGen{1};

// The page ends: the output stream is closed (no silent playback afterwards) and decodes still
// running for it are ignored when they finish.
void audioReset() {
  gAudioGen++;
  if (gStream) {
    AAudioStream_requestStop(gStream);
    AAudioStream_close(gStream);  // waits for a running callback
    gStream = nullptr;
  }
  gReopen = false;
  std::lock_guard<std::mutex> lk(gMu);
  gVoices.clear();
  gBuffers.clear();
}

void audioPause(bool paused) {
  std::lock_guard<std::mutex> lk(gMu);
  gPaused = paused;
  if (!gStream) return;
  if (paused)
    AAudioStream_requestPause(gStream);
  else
    AAudioStream_requestStart(gStream);
}

static void ensureStream() {
  if (gReopen.exchange(false) && gStream) {
    AAudioStream_close(gStream);
    gStream = nullptr;
  }
  openStream();
}

// audioRate() -> output sample rate (AudioContext.sampleRate)
static void A_rate(const v8::FunctionCallbackInfo<v8::Value>& a) {
  ensureStream();
  a.GetReturnValue().Set(gOutRate);
}

// audioBufferInfo(id) -> [length (frames at the context rate), channels] or null
static void A_info(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  int id = (int)num(iso->GetCurrentContext(), a[0]);
  std::lock_guard<std::mutex> lk(gMu);
  auto it = gBuffers.find(id);
  if (it == gBuffers.end()) {
    a.GetReturnValue().SetNull();
    return;
  }
  auto arr = v8::Array::New(iso, 3);
  auto ctx = iso->GetCurrentContext();
  auto& b = *it->second;
  arr->Set(ctx, 0, v8::Number::New(iso, (double)b.frames)).Check();
  arr->Set(ctx, 1, v8::Integer::New(iso, b.channels)).Check();
  arr->Set(ctx, 2, v8::Integer::New(iso, b.rate)).Check();
  a.GetReturnValue().Set(arr);
}

// audioPlay(bufferId, offsetSec, durationSec|-1, gain) -> voice id
static void A_play(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto ctx = a.GetIsolate()->GetCurrentContext();
  ensureStream();
  int id = (int)num(ctx, a[0]);
  double off = num(ctx, a[1]), dur = num(ctx, a[2], -1);
  float gain = (float)num(ctx, a[3], 1);
  std::lock_guard<std::mutex> lk(gMu);
  auto it = gBuffers.find(id);
  if (it == gBuffers.end()) {
    a.GetReturnValue().Set(0);
    return;
  }
  auto b = it->second;
  Voice v;
  v.id = gNextVoice++;
  v.buf = b;
  v.pos = std::max(0.0, off) * b->rate;
  v.end = dur >= 0 ? std::min((double)b->frames, v.pos + dur * b->rate) : (double)b->frames;
  v.step = (double)b->rate / gOutRate;
  v.gain = gain;
  if (b->frames > 0 && v.pos < v.end) gVoices.push_back(v);
  a.GetReturnValue().Set(v.id);
}

static void A_stop(const v8::FunctionCallbackInfo<v8::Value>& a) {
  int id = (int)num(a.GetIsolate()->GetCurrentContext(), a[0]);
  std::lock_guard<std::mutex> lk(gMu);
  gVoices.erase(
      std::remove_if(gVoices.begin(), gVoices.end(), [id](const Voice& v) { return v.id == id; }), gVoices.end());
}

static void A_gain(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto ctx = a.GetIsolate()->GetCurrentContext();
  int id = (int)num(ctx, a[0]);
  float g = (float)num(ctx, a[1], 1);
  std::lock_guard<std::mutex> lk(gMu);
  for (auto& v : gVoices)
    if (v.id == id) v.gain = g;
}

// audioActive(voiceId) -> still playing
static void A_active(const v8::FunctionCallbackInfo<v8::Value>& a) {
  int id = (int)num(a.GetIsolate()->GetCurrentContext(), a[0]);
  std::lock_guard<std::mutex> lk(gMu);
  bool on = false;
  for (auto& v : gVoices)
    if (v.id == id) on = true;
  a.GetReturnValue().Set(on);
}

void installAudio(v8::Isolate* iso, v8::Local<v8::Object> host) {
  setFn(iso, host, "audioRate", A_rate);
  setFn(iso, host, "audioBufferInfo", A_info);
  setFn(iso, host, "audioPlay", A_play);
  setFn(iso, host, "audioStop", A_stop);
  setFn(iso, host, "audioGain", A_gain);
  setFn(iso, host, "audioActive", A_active);
}

}  // namespace rt

// Decoded PCM from Java (Host.decodeAudio -> MediaCodec): interleaved 16-bit samples.
extern "C" JNIEXPORT void JNICALL Java_jp_dya_offline_rt_NativeRuntime_nAudioPcm(
    JNIEnv* e, jclass, jint id, jint gen, jshortArray pcm, jint rate, jint channels) {
  if (gen != rt::gAudioGen) return;  // decoded for a page that has ended
  auto b = std::make_shared<rt::PcmBuffer>();
  b->rate = rate;
  b->channels = channels == 1 ? 1 : 2;
  jsize n = e->GetArrayLength(pcm);
  std::vector<jshort> s(n);
  e->GetShortArrayRegion(pcm, 0, n, s.data());
  if (channels > 2) {
    // keep the first two channels
    size_t frames = n / channels;
    b->data.resize(frames * 2);
    for (size_t i = 0; i < frames; i++) {
      b->data[i * 2] = s[i * channels] / 32768.f;
      b->data[i * 2 + 1] = s[i * channels + 1] / 32768.f;
    }
    b->frames = frames;
  } else {
    b->data.resize(n);
    for (jsize i = 0; i < n; i++) b->data[i] = s[i] / 32768.f;
    b->frames = n / b->channels;
  }
  std::lock_guard<std::mutex> lk(rt::gMu);
  if (gen != rt::gAudioGen) return;
  rt::gBuffers[id] = b;
}
