/* Copies named as an instrumented object names them, with glibc's symbol version: bytes, result, tags of every byte written, and the abort of the fortified forms. */
#define _GNU_SOURCE
#undef NDEBUG
#include <assert.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wchar.h>

#include "dift_support.h"

#if defined(__x86_64__)
#define BASE "GLIBC_2.2.5"
#define CHK "GLIBC_2.3.4"
#define WIDE "GLIBC_2.4"
#elif defined(__aarch64__)
#define BASE "GLIBC_2.17"
#define CHK "GLIBC_2.17"
#define WIDE "GLIBC_2.17"
#else
#define BASE "GLIBC_2.27"
#define CHK "GLIBC_2.27"
#define WIDE "GLIBC_2.27"
#endif
#define NAME(alias, function, version) __asm__(".symver " #alias ", " #function "@" version)
NAME(t_memmove_chk, __memmove_chk, CHK); extern void *t_memmove_chk(void *, const void *, size_t, size_t);
NAME(t_strcpy_chk, __strcpy_chk, CHK); extern char *t_strcpy_chk(char *, const char *, size_t);
NAME(t_strncpy_chk, __strncpy_chk, CHK); extern char *t_strncpy_chk(char *, const char *, size_t, size_t);
NAME(t_strcat_chk, __strcat_chk, CHK); extern char *t_strcat_chk(char *, const char *, size_t);
NAME(t_stpcpy_chk, __stpcpy_chk, CHK); extern char *t_stpcpy_chk(char *, const char *, size_t);
NAME(t_stpcpy, stpcpy, BASE); extern char *t_stpcpy(char *, const char *);
NAME(t_strndup, strndup, BASE); extern char *t_strndup(const char *, size_t);
NAME(t_strlcat, strlcat, "GLIBC_2.38"); extern size_t t_strlcat(char *, const char *, size_t);
NAME(t_wmemmove, wmemmove, BASE); extern wchar_t *t_wmemmove(wchar_t *, const wchar_t *, size_t);
NAME(t_wmemmove_chk, __wmemmove_chk, WIDE); extern wchar_t *t_wmemmove_chk(wchar_t *, const wchar_t *, size_t, size_t);

/* Tags of the two arrays below and of one heap block; everything else is a test error. */
dift_tag_t dift_reg_tags[DIFT_REG_TAGS_SIZE];
static struct { _Alignas(16) char s[64], d[64]; } m;
static dift_tag_t tags[sizeof m], heap_tags[64]; static char *heap;
static dift_tag_t *at(const void *a) {
    uintptr_t p = (uintptr_t)a, b = (uintptr_t)&m, h = (uintptr_t)heap;
    if (p >= b && p < b + sizeof m) return tags + (p - b);
    assert(heap && p >= h && p < h + sizeof heap_tags); return heap_tags + (p - h);
}
void dift_set_mem_tags(void *a, dift_tag_t t, size_t n) { for (size_t i = 0; i < n; i++) { if (!heap && !((uintptr_t)a >= (uintptr_t)&m && (uintptr_t)a < (uintptr_t)(&m + 1))) heap = a; *at((char *)a + i) = t; } }
void dift_copy_mem_tags(void *d, const void *s, size_t n) { for (size_t i = 0; i < n; i++) *at((char *)d + i) = *at((const char *)s + i); }
void dift_move_mem_tags(void *d, const void *s, size_t n) { dift_tag_t t[64]; assert(n <= 64); for (size_t i = 0; i < n; i++) t[i] = *at((const char *)s + i); for (size_t i = 0; i < n; i++) *at((char *)d + i) = t[i]; }

/* source "abcdef" with the tags 1 2 3 4 5 6 and 7 on its terminator; destination full of 'x' with tag 9 */
static void reset(void) {
    memset(&m, 'x', sizeof m); memset(tags, 9, sizeof tags); memcpy(m.s, "abcdef", 7);
    for (int i = 0; i < 7; i++) *at(m.s + i) = i + 1;
    memset(dift_reg_tags, 0, sizeof dift_reg_tags); dift_reg_tags[DIFT_ARG0] = 5; heap = NULL;
}
static void expect(const char *a, const char *bytes, size_t n, const char *digits) {
    assert(!memcmp(a, bytes, n) && strlen(digits) == n);
    for (size_t i = 0; i < n; i++) if (*at(a + i) != digits[i] - '0') { fprintf(stderr, "byte %zu has tag %d, not %c\n", i, *at(a + i), digits[i]); abort(); }
}
#define ABORTS(call) do { pid_t c = fork(); if (!c) { close(STDERR_FILENO); call; _exit(0); } int st; assert(waitpid(c, &st, 0) == c && WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT); } while (0)

int main(void) {
    reset(); assert(t_memmove_chk(m.d, m.s, 4, 4) == m.d && dift_reg_tags[DIFT_RET] == 5); expect(m.d, "abcdx", 5, "12349");
    reset(); assert(t_memmove_chk(m.s + 2, m.s, 4, 62) == m.s + 2); expect(m.s, "ababcd", 6, "121234");       /* overlap */
    reset(); assert(t_strcpy_chk(m.d, m.s, 7) == m.d && dift_reg_tags[DIFT_RET] == 5); expect(m.d, "abcdef\0x", 8, "12345609");
    reset(); assert(t_strncpy_chk(m.d, m.s, 4, 4) == m.d); expect(m.d, "abcdx", 5, "12349");                   /* no terminator */
    reset(); assert(t_strncpy_chk(m.d, m.s, 9, 64) == m.d); expect(m.d, "abcdef\0\0\0x", 10, "1234560009");     /* padding */
    reset(); memcpy(m.d, "xy", 3); assert(t_strcat_chk(m.d, m.s, 9) == m.d && dift_reg_tags[DIFT_RET] == 5); expect(m.d, "xyabcdef\0x", 10, "9912345609");
    reset(); assert(t_stpcpy(m.d, m.s) == m.d + 6); expect(m.d, "abcdef\0x", 8, "12345609");
    reset(); assert(t_stpcpy_chk(m.d, m.s, 7) == m.d + 6); expect(m.d, "abcdef\0x", 8, "12345609");
    reset(); char *p = t_strndup(m.s, 3); assert(p && p == heap && dift_reg_tags[DIFT_RET] == 0); expect(p, "abc", 4, "1230"); free(p);
    reset(); p = t_strndup(m.s, 40); assert(p && p == heap); expect(p, "abcdef", 7, "1234560"); free(p);
    reset(); memcpy(m.d, "xy", 3); assert(t_strlcat(m.d, m.s, 64) == 8 && dift_reg_tags[DIFT_RET] == 0); expect(m.d, "xyabcdef\0x", 10, "9912345609");
    reset(); memcpy(m.d, "xy", 3); assert(t_strlcat(m.d, m.s, 6) == 8); expect(m.d, "xyabc\0x", 7, "9912309");  /* cut short */
    reset(); assert(t_strlcat(m.d, m.s, 5) == 11); expect(m.d, "xxxxxx", 6, "999999");                          /* no terminator within size */
    reset(); assert(t_wmemmove((wchar_t *)m.d, (wchar_t *)m.s, 1) == (wchar_t *)m.d); expect(m.d, "abcdx", 5, "12349");
    reset(); assert(t_wmemmove_chk((wchar_t *)m.d, (wchar_t *)m.s, 1, 1) == (wchar_t *)m.d); expect(m.d, "abcdx", 5, "12349");
    reset(); m.s[0] = 0; assert(t_stpcpy(m.d, m.s) == m.d); expect(m.d, "\0x", 2, "09");                         /* empty string */

    ABORTS(t_memmove_chk(m.d, m.s, 5, 4)); ABORTS(t_strcpy_chk(m.d, "abcdef", 6)); ABORTS(t_strncpy_chk(m.d, "abcdef", 5, 4));
    ABORTS(t_stpcpy_chk(m.d, "abcdef", 6)); ABORTS((memcpy(m.d, "xy", 3), t_strcat_chk(m.d, "abcdef", 8))); ABORTS(t_wmemmove_chk((wchar_t *)m.d, (wchar_t *)m.s, 2, 1));
    puts("all copies as expected");
    return 0;
}
