/* Calls as an instrumented object names them, with glibc's symbol version, reach Teapot's taint sources. */
#define _GNU_SOURCE
#undef NDEBUG
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "dift_support.h"

#if defined(__x86_64__)
__asm__(".symver call_fread, __fread_chk@GLIBC_2.7");
__asm__(".symver call_read, __read_chk@GLIBC_2.4");
__asm__(".symver call_fgets, __fgets_chk@GLIBC_2.4");
#elif defined(__aarch64__)
__asm__(".symver call_fread, __fread_chk@GLIBC_2.17");
__asm__(".symver call_read, __read_chk@GLIBC_2.17");
__asm__(".symver call_fgets, __fgets_chk@GLIBC_2.17");
#else
__asm__(".symver call_fread, __fread_chk@GLIBC_2.27");
__asm__(".symver call_read, __read_chk@GLIBC_2.27");
__asm__(".symver call_fgets, __fgets_chk@GLIBC_2.27");
#endif
extern size_t call_fread(void *, size_t, size_t, size_t, FILE *);
extern ssize_t call_read(int, void *, size_t, size_t);
extern char *call_fgets(char *, size_t, int, FILE *);

dift_tag_t dift_reg_tags[DIFT_REG_TAGS_SIZE];
static struct { void *address; dift_tag_t tag; size_t length; } tagged;
void dift_set_mem_tags(void *address, dift_tag_t tag, size_t length) {
    if (tag) { tagged.address = address; tagged.tag = tag; tagged.length = length; }
}
void dift_copy_mem_tags(void *d, const void *s, size_t n) { (void)d; (void)s; (void)n; }
void dift_move_mem_tags(void *d, const void *s, size_t n) { (void)d; (void)s; (void)n; }

static void expect(void *address, size_t length) {
    assert(tagged.address == address && tagged.tag == TAG_ATTACKER && tagged.length == length);
    memset(&tagged, 0, sizeof(tagged));
}

int main(void) {
    char buffer[16];
    int fd = memfd_create("input", 0);
    assert(write(fd, "abcdefgh\nij", 11) == 11 && lseek(fd, 0, SEEK_SET) == 0);
    FILE *stream = fdopen(fd, "r");

    assert(call_fread(buffer, sizeof(buffer), 2, 2, stream) == 2 && !memcmp(buffer, "abcd", 4));
    expect(buffer, 4);
    assert(call_fgets(buffer, sizeof(buffer), 100, stream) == buffer && !strcmp(buffer, "efgh\n"));
    expect(buffer, 5);
    assert(lseek(fd, 0, SEEK_SET) == 0);
    assert(call_read(fd, buffer, 3, sizeof(buffer)) == 3 && !memcmp(buffer, "abc", 3));
    expect(buffer, 3);

    pid_t child = fork();
    if (child == 0) {
        close(STDERR_FILENO);
        call_read(fd, buffer, sizeof(buffer) + 1, sizeof(buffer));
        _exit(0);
    }
    int status;
    assert(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    return 0;
}
