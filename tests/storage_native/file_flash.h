#pragma once
// Native test adapter. Existing files must have the exact partition length.
// No truncation or erasure of an existing file; each NOR operation calls fsync.
#include "polyglot/store.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

class FileFlash final : public polyglot::StoreFlash {
 public:
  explicit FileFlash(const char* path) {
    fd_ = open(path,O_RDWR|O_CREAT|O_EXCL,0600);
    const bool fresh = fd_ >= 0;
    if (!fresh) fd_ = open(path,O_RDWR);
    if (fd_ < 0 || flock(fd_,LOCK_EX|LOCK_NB) != 0) return;
    struct stat st{};
    if (fstat(fd_,&st) != 0 || !S_ISREG(st.st_mode)) return;
    if (fresh) {
      if (!erase(0,SIZE)) return;
    } else if (st.st_size != off_t(SIZE)) return;
    ready = true;
  }
  ~FileFlash() override { if (fd_ >= 0) close(fd_); }
  bool read(size_t o, void* data, size_t n) override {
    return o <= SIZE && n <= SIZE-o && pread(fd_,data,n,off_t(o)) == ssize_t(n);
  }
  bool program(size_t o, const void* data, size_t n) override {
    auto* p = static_cast<const uint8_t*>(data);
    uint8_t old[256];
    for (size_t i=0; i<n; i+=sizeof(old)) {
      auto k = std::min(n-i,sizeof(old));
      if (!read(o+i,old,k)) return false;
      for (size_t j=0; j<k; ++j) if ((old[j] & p[i+j]) != p[i+j]) return false;
    }
    return pwrite(fd_,p,n,off_t(o)) == ssize_t(n) && fsync(fd_) == 0;
  }
  bool erase(size_t o, size_t n) override {
    if (o % 4096 || n % 4096 || o > SIZE || n > SIZE-o) return false;
    std::array<uint8_t,4096> erased; erased.fill(255);
    for (size_t i=0; i<n; i+=erased.size())
      if (pwrite(fd_,erased.data(),erased.size(),off_t(o+i)) != ssize_t(erased.size())) return false;
    return fsync(fd_) == 0;
  }
  bool ready = false;
 private:
  int fd_ = -1;
};
