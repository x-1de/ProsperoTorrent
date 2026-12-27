#pragma once
#include <sys/types.h>
#include <sys/uio.h>

#include <cstdint>
#include <string>

// exFAT and FAT32 have no sparse files. Growing a file there makes the kernel write zeros
// over the whole gap inside one system call, and on the PS5 the console stands still
// until it is done: minutes for a large torrent, because libtorrent gives a file its full
// size before the first write.
//
// The linker sends libtorrent's ftruncate, pwrite and pwritev through these functions
// (see CMakeLists.txt). On drives without sparse files growing ahead of the data is
// skipped, and a gap that does arise is filled in small steps, so that other programs
// get their turn. Everywhere else the calls pass straight through.
namespace pt::gap_guard {

// Starts guarding the file system that holds `path`.
void watch(const std::string& path);
bool watched(int fd);
// Makes a running fill give up, so that the program can stop.
void abort_fills(bool on);

int truncate(int fd, off_t size);
ssize_t write(int fd, const void* data, size_t size, off_t offset);
ssize_t writev(int fd, const iovec* iov, int count, off_t offset);

}  // namespace pt::gap_guard
