/* Taint sources behind glibc's fortified entry points.
 *
 * Code built with _FORTIFY_SOURCE calls __fread_chk, __read_chk and
 * __fgets_chk. Teapot leaves these calls alone, and instrumented objects name
 * them with glibc's symbol version, so an unversioned definition would not be
 * found. LLD binds the program's calls to the versioned ones below. */
#include "dift_support.h"

#include <errno.h>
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
extern size_t _IO_getline(FILE *stream, char *buffer, size_t size, int delimiter, int extract);
extern DIFT_WRAPPER(fread, size_t, void *buffer, size_t size, size_t count, FILE *stream);
extern DIFT_WRAPPER(read, ssize_t, int fd, void *buf, size_t count);

DIFT_WRAPPER(__fread_chk, size_t, void *buffer, size_t buffer_size, size_t size, size_t count, FILE *stream) {
    if (size && count > buffer_size / size) __chk_fail();
    return fread__dift_wrapper__(buffer, size, count, stream);
}

DIFT_WRAPPER(__read_chk, ssize_t, int fd, void *buffer, size_t count, size_t buffer_size) {
    if (count > buffer_size) __chk_fail();
    return read__dift_wrapper__(fd, buffer, count);
}

/* glibc's own steps, as in the fgets wrapper: the function does not tell how much it read, NULs included.
 * Unlike fgets, n == 1 gives NULL, and a line that does not fit into buffer_size aborts. */
DIFT_WRAPPER(__fgets_chk, char *, char *str, size_t buffer_size, int n, FILE *stream) {
    const dift_tag_t str_tag = dift_reg_tags[DIFT_ARG0];
    char *result = NULL;
    if (n > 0) {
        flockfile(stream);
        const int previous_error = stream->_flags & _IO_ERR_SEEN;
        stream->_flags &= ~_IO_ERR_SEEN;
        const size_t limit = (size_t)n - 1 < buffer_size ? (size_t)n - 1 : buffer_size;
        const size_t count = _IO_getline(stream, str, limit, '\n', 1);
        const int saved_errno = errno;
        if (count) dift_set_mem_tags(str, TAG_ATTACKER, count);
        if (count && (!ferror(stream) || saved_errno == EAGAIN)) {
            if (count >= buffer_size) __chk_fail();
            str[count] = '\0';
            dift_set_mem_tags(str + count, 0, 1);
            result = str;
        }
        stream->_flags |= previous_error;
        funlockfile(stream);
        errno = saved_errno;
    }
    dift_reg_tags[DIFT_RET] = result ? str_tag : 0;
    return result;
}
