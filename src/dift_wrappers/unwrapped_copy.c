/* Copies that Teapot leaves to libc.
 *
 * Teapot redirects strncpy, strcpy, strcat, memmove and others to wrappers
 * that carry the tags along, but not their fortified forms nor stpcpy,
 * strndup, strlcat and wmemmove. libc then copies the bytes and leaves the
 * tags behind. As in fortified_input.c, LLD binds the program's versioned
 * calls to the definitions below; relinking is enough.
 *
 * Every byte written gets the tag of the byte it comes from. A terminator that
 * the function itself writes is untagged, as is strncpy's padding. None of
 * these may call the libc function of the same name: that call would bind to
 * the definition here. */
#define _GNU_SOURCE
#include "dift_support.h"

#include <string.h>
#include <wchar.h>

#if defined(__x86_64__)
#define BASE_VERSION "GLIBC_2.2.5"
#define COPY_CHK_VERSION "GLIBC_2.3.4"
#define WIDE_CHK_VERSION "GLIBC_2.4"
#elif defined(__aarch64__)
#define BASE_VERSION "GLIBC_2.17"
#define COPY_CHK_VERSION "GLIBC_2.17"
#define WIDE_CHK_VERSION "GLIBC_2.17"
#elif defined(__riscv)
#define BASE_VERSION "GLIBC_2.27"
#define COPY_CHK_VERSION "GLIBC_2.27"
#define WIDE_CHK_VERSION "GLIBC_2.27"
#endif

#define BIND(function, version) \
    __asm__(".symver " #function "__dift_wrapper__, " #function "@" version)
BIND(__memmove_chk, COPY_CHK_VERSION);
BIND(__strcpy_chk, COPY_CHK_VERSION);
BIND(__strncpy_chk, COPY_CHK_VERSION);
BIND(__strcat_chk, COPY_CHK_VERSION);
BIND(__stpcpy_chk, COPY_CHK_VERSION);
BIND(stpcpy, BASE_VERSION);
BIND(strndup, BASE_VERSION);
BIND(strlcat, "GLIBC_2.38");
BIND(wmemmove, BASE_VERSION);
BIND(__wmemmove_chk, WIDE_CHK_VERSION);

extern void __chk_fail(void) __attribute__((noreturn));
extern DIFT_WRAPPER(malloc, void *, size_t size);
extern DIFT_WRAPPER(memmove, void *, void *dest, const void *src, size_t count);
extern DIFT_WRAPPER(strncpy, char *, char *dest, const char *src, size_t num);

/* Copies length bytes and writes an untagged terminator behind them. */
static char *copy_string(char *dest, const char *src, size_t length) {
    memcpy(dest, src, length);
    dift_copy_mem_tags(dest, src, length);
    dest[length] = '\0';
    dift_set_mem_tags(dest + length, 0, 1);
    return dest + length;
}

DIFT_WRAPPER(__memmove_chk, void *, void *dest, const void *src, size_t count, size_t destlen) {
    if (count > destlen) __chk_fail();
    return memmove__dift_wrapper__(dest, src, count);
}

DIFT_WRAPPER(__strcpy_chk, char *, char *dest, const char *src, size_t destlen) {
    size_t length = strlen(src);
    if (length >= destlen) __chk_fail();
    copy_string(dest, src, length);
    dift_reg_tags[DIFT_RET] = dift_reg_tags[DIFT_ARG0];
    return dest;
}

DIFT_WRAPPER(__strncpy_chk, char *, char *dest, const char *src, size_t count, size_t destlen) {
    if (count > destlen) __chk_fail();
    return strncpy__dift_wrapper__(dest, src, count);
}

DIFT_WRAPPER(__strcat_chk, char *, char *dest, const char *src, size_t destlen) {
    size_t used = strnlen(dest, destlen), length = strlen(src);
    if (used == destlen || length >= destlen - used) __chk_fail();
    copy_string(dest + used, src, length);
    dift_reg_tags[DIFT_RET] = dift_reg_tags[DIFT_ARG0];
    return dest;
}

DIFT_WRAPPER(stpcpy, char *, char *dest, const char *src) {
    char *end = copy_string(dest, src, strlen(src));
    dift_reg_tags[DIFT_RET] = dift_reg_tags[DIFT_ARG0];
    return end;
}

DIFT_WRAPPER(__stpcpy_chk, char *, char *dest, const char *src, size_t destlen) {
    size_t length = strlen(src);
    if (length >= destlen) __chk_fail();
    char *end = copy_string(dest, src, length);
    dift_reg_tags[DIFT_RET] = dift_reg_tags[DIFT_ARG0];
    return end;
}

DIFT_WRAPPER(strndup, char *, const char *src, size_t count) {
    size_t length = strnlen(src, count);
    char *copy = malloc__dift_wrapper__(length + 1);
    if (copy) copy_string(copy, src, length);
    dift_reg_tags[DIFT_RET] = 0;
    return copy;
}

/* The result is the length that dest would have had with unlimited room. */
DIFT_WRAPPER(strlcat, size_t, char *dest, const char *src, size_t size) {
    size_t used = strnlen(dest, size), length = strlen(src);
    if (used < size) {
        size_t room = size - used - 1;
        copy_string(dest + used, src, length < room ? length : room);
    }
    dift_reg_tags[DIFT_RET] = 0;
    return used + length;
}

DIFT_WRAPPER(wmemmove, wchar_t *, wchar_t *dest, const wchar_t *src, size_t count) {
    return memmove__dift_wrapper__(dest, src, count * sizeof(wchar_t));
}

DIFT_WRAPPER(__wmemmove_chk, wchar_t *, wchar_t *dest, const wchar_t *src, size_t count, size_t destlen) {
    if (count > destlen) __chk_fail();
    return memmove__dift_wrapper__(dest, src, count * sizeof(wchar_t));
}
