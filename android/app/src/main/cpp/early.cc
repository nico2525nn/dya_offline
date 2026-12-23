// SPDX-License-Identifier: GPL-3.0-or-later
#include "early.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

namespace rt {

static std::string gDir;

const std::string& earlyDir() { return gDir; }

// There from the start until the page has loaded. Compiled code is run without further checks, so a
// start that ended in between may have ended because of it: then the next one begins with nothing.
static std::string marker() { return gDir + "/starting"; }

static void removeAll(const std::string& dir) {
  DIR* d = opendir(dir.c_str());
  if (!d) return;
  while (dirent* f = readdir(d))
    if (f->d_name[0] != '.') unlink((dir + "/" + f->d_name).c_str());
  closedir(d);
}

void earlyBegin(const std::string& dir) {
  gDir = dir;
  mkdir(gDir.c_str(), 0700);
  if (access(marker().c_str(), F_OK) == 0) {
    LOGW("the last start did not end well: nothing is taken from it");
    removeAll(gDir);
  }
  int fd = open(marker().c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0)
    gDir.clear();  // no place to keep anything
  else
    close(fd);
}

void earlyDone() {
  if (!gDir.empty()) unlink(marker().c_str());
}

// ---------------------------------------------------------------- threads

static std::mutex gLock;
static std::deque<std::function<void()>> gJobs;
static int gThreads = 0;

static void work() {
  pthread_setname_np(pthread_self(), "dya-early");
  std::unique_lock<std::mutex> l(gLock);
  while (!gJobs.empty()) {
    auto job = std::move(gJobs.front());
    gJobs.pop_front();
    l.unlock();
    job();
    job = nullptr;
    l.lock();
  }
  gThreads--;
}

void earlyRun(std::function<void()> job) {
  std::lock_guard<std::mutex> l(gLock);
  gJobs.push_back(std::move(job));
  static const int most = std::clamp((int)std::thread::hardware_concurrency() / 2, 1, 4);
  if (gThreads < most) {
    gThreads++;
    std::thread(work).detach();
  }
}

// ---------------------------------------------------------------- files

// Only against damage (a disk, a bug), not against somebody who can write the app's files.
uint64_t hashBytes(const void* data, size_t n, uint64_t seed) {
  constexpr uint64_t k = 0x9E3779B97F4A7C15ull;
  const uint8_t* p = (const uint8_t*)data;
  uint64_t a = seed ^ (n * k), b = k;
  auto mix = [](uint64_t h, uint64_t v) {
    h = (h ^ v) * 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 32);
  };
  for (; n >= 16; p += 16, n -= 16) {
    uint64_t v[2];
    memcpy(v, p, 16);
    a = mix(a, v[0]);
    b = mix(b, v[1]);
  }
  uint64_t v[2] = {0, 0};
  memcpy(v, p, n);
  return mix(mix(a, v[0]), mix(b, v[1]));
}

Mapped::Mapped(const std::string& path, bool readNow) {
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;
  struct stat st;
  if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
    void* p = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE | (readNow ? MAP_POPULATE : 0), fd, 0);
    if (p != MAP_FAILED) {
      p_ = (const uint8_t*)p;
      n_ = (size_t)st.st_size;
    }
  }
  close(fd);
}

Mapped::~Mapped() {
  if (p_) munmap((void*)p_, n_);
}

Mapped& Mapped::operator=(Mapped&& o) noexcept {
  std::swap(p_, o.p_);
  std::swap(n_, o.n_);
  return *this;
}

static bool writeAll(int fd, const void* data, size_t n) {
  for (const uint8_t* p = (const uint8_t*)data; n > 0;) {
    ssize_t w = write(fd, p, n);
    if (w <= 0) return false;
    p += w;
    n -= (size_t)w;
  }
  return true;
}

bool writeWhole(const std::string& path, const std::string& head, const void* data, size_t n) {
  std::string tmp = path + ".tmp";
  int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  bool ok = writeAll(fd, head.data(), head.size()) && writeAll(fd, data, n);
  close(fd);
  if (ok && rename(tmp.c_str(), path.c_str()) == 0) return true;
  unlink(tmp.c_str());
  return false;
}

}  // namespace rt
