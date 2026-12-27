#include "storage/gap_guard.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <iterator>
#include <mutex>

#ifdef __linux__  // libtorrent is built with 64-bit file offsets there
#define PT_REAL(name) __real_##name##64
#define PT_WRAP(name) __wrap_##name##64
#else
#define PT_REAL(name) __real_##name
#define PT_WRAP(name) __wrap_##name
#endif

extern "C" {
int PT_REAL(ftruncate)(int, off_t);
ssize_t PT_REAL(pwrite)(int, const void*, size_t, off_t);
ssize_t PT_REAL(pwritev)(int, const iovec*, int, off_t);
}

namespace pt::gap_guard {
namespace {

constexpr off_t kStep = 1 << 20;
char zeros[kStep];  // never written; not const, which would put 1 MB of zeros into the program file

std::atomic<dev_t> devices[16];  // 0 = unused
std::atomic<int> device_count{0};
std::atomic<bool> stopping{false};
// Held while a write may move the end of a guarded file. Without it a fill could put
// zeros over data that another thread has just appended.
std::mutex growing;

bool guarded(dev_t dev) {
  for (int i = 0, n = device_count; i < n; i++) if (devices[i] == dev) return true;
  return false;
}

template <class Write>
ssize_t write_at(int fd, off_t offset, size_t size, Write real) {
  struct stat st;
  if (device_count == 0 || ::fstat(fd, &st) != 0 || !guarded(st.st_dev)) return real();
  if (offset + off_t(size) <= st.st_size) return real();  // stays inside the file
  for (;;) {
    std::lock_guard<std::mutex> l(growing);  // released after every step
    if (::fstat(fd, &st) != 0) return -1;
    if (st.st_size >= offset) return real();
    if (stopping) { errno = ECANCELED; return -1; }
    ssize_t n = PT_REAL(pwrite)(fd, zeros, size_t(std::min(kStep, offset - st.st_size)), st.st_size);
    if (n < 0 && errno != EINTR) return -1;
    if (n == 0) { errno = EIO; return -1; }
  }
}

}  // namespace

void watch(const std::string& path) {
  static std::mutex mu;
  std::lock_guard<std::mutex> l(mu);
  struct stat st;
  if (::stat(path.c_str(), &st) != 0 || guarded(st.st_dev)) return;
  int n = device_count;
  // drives come and go: with a full table the oldest entry makes room
  if (n == int(std::size(devices))) { for (int i = 1; i < n; i++) devices[i - 1] = devices[i].load(); devices[n - 1] = st.st_dev; return; }
  devices[n] = st.st_dev;
  device_count = n + 1;
}

bool watched(int fd) { struct stat st; return ::fstat(fd, &st) == 0 && guarded(st.st_dev); }

void abort_fills(bool on) { stopping = on; }

int truncate(int fd, off_t size) {
  struct stat st;
  if (device_count > 0 && ::fstat(fd, &st) == 0 && guarded(st.st_dev) && size > st.st_size) return 0;
  return PT_REAL(ftruncate)(fd, size);
}

ssize_t write(int fd, const void* data, size_t size, off_t offset) {
  return write_at(fd, offset, size, [&] { return PT_REAL(pwrite)(fd, data, size, offset); });
}

ssize_t writev(int fd, const iovec* iov, int count, off_t offset) {
  size_t size = 0;
  for (int i = 0; i < count; i++) size += iov[i].iov_len;
  return write_at(fd, offset, size, [&] { return PT_REAL(pwritev)(fd, iov, count, offset); });
}

}  // namespace pt::gap_guard

extern "C" {
int PT_WRAP(ftruncate)(int fd, off_t size) { return pt::gap_guard::truncate(fd, size); }
ssize_t PT_WRAP(pwrite)(int fd, const void* d, size_t n, off_t o) { return pt::gap_guard::write(fd, d, n, o); }
ssize_t PT_WRAP(pwritev)(int fd, const iovec* v, int n, off_t o) { return pt::gap_guard::writev(fd, v, n, o); }
}
