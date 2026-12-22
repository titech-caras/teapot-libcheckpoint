/* Taint sources behind glibc's fortified entry points.
 *
 * Code built with _FORTIFY_SOURCE calls __fread_chk, __read_chk and
 * __fgets_chk. Teapot leaves these calls alone, and instrumented objects name
 * them with glibc's symbol version, so an unversioned definition would not be
 * found. LLD binds the program's calls to the versioned ones below. */
#include "dift_support.h"

#include <stdio.h>
#include <sys/types.h>

#if defined(__x86_64__)
#define FREAD_CHK_VERSION "GLIBC_2.7"
#define CHK_VERSION "GLIBC_2.4"
#elif defined(__aarch64__)
#define FREAD_CHK_VERSION "GLIBC_2.17"
#define CHK_VERSION "GLIBC_2.17"
#elif defined(__riscv)
#define FREAD_CHK_VERSION "GLIBC_2.27"
#define CHK_VERSION "GLIBC_2.27"
#endif

__asm__(".symver __fread_chk__dift_wrapper__, __fread_chk@" FREAD_CHK_VERSION);
__asm__(".symver __read_chk__dift_wrapper__, __read_chk@" CHK_VERSION);
__asm__(".symver __fgets_chk__dift_wrapper__, __fgets_chk@" CHK_VERSION);

extern void __chk_fail(void) __attribute__((noreturn));
extern DIFT_WRAPPER(fread, size_t, void *buffer, size_t size, size_t count, FILE *stream);
extern DIFT_WRAPPER(read, ssize_t, int fd, void *buf, size_t count);
extern DIFT_WRAPPER(fgets, char *, char *str, int n, FILE *stream);

DIFT_WRAPPER(__fread_chk, size_t, void *buffer, size_t buffer_size, size_t size, size_t count, FILE *stream) {
    if (size && count > buffer_size / size) __chk_fail();
    return fread__dift_wrapper__(buffer, size, count, stream);
}

DIFT_WRAPPER(__read_chk, ssize_t, int fd, void *buffer, size_t count, size_t buffer_size) {
    if (count > buffer_size) __chk_fail();
    return read__dift_wrapper__(fd, buffer, count);
}

/* n above buffer_size is an error only if the line does not fit; it is cut short here, where glibc aborts. */
DIFT_WRAPPER(__fgets_chk, char *, char *str, size_t buffer_size, int n, FILE *stream) {
    if (buffer_size == 0) __chk_fail();
    return fgets__dift_wrapper__(str, n > 0 && (size_t)n > buffer_size ? (int)buffer_size : n, stream);
}
