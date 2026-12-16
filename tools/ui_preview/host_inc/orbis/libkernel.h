#pragma once
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

typedef void* OrbisKernelEqueue;
typedef struct OrbisKernelEvent { int unused; } OrbisKernelEvent;

static inline int sceKernelOpen(const char* p, int f, int m) { return open(p, f, m); }
static inline int sceKernelClose(int fd) { return close(fd); }
static inline ssize_t sceKernelRead(int fd, void* b, size_t n) { return read(fd, b, n); }
static inline ssize_t sceKernelWrite(int fd, const void* b, size_t n) { return write(fd, b, n); }
static inline int sceKernelUnlink(const char* p) { return unlink(p); }
static inline off_t sceKernelLseek(int fd, off_t o, int w) { return lseek(fd, o, w); }
