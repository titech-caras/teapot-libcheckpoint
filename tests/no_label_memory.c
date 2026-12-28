/* A runtime without memory for labels (TEAPOT_ENABLE_DIFT_RUNTIME=OFF): the
 * wrappers that every program uses must not touch it. */
#undef NDEBUG
#include "dift_support.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

void *mmap__teapot_wrapper__(void *, size_t, int, int, int, off_t);
void *mmap64__teapot_wrapper__(void *, size_t, int, int, int, off_t);

int main(void) {
    FILE *file = tmpfile();
    assert(file && fputs("content", file) >= 0 && fflush(file) == 0);
    char *first = mmap__teapot_wrapper__(NULL, 7, PROT_READ, MAP_PRIVATE, fileno(file), 0);
    char *second = mmap64__teapot_wrapper__(NULL, 7, PROT_READ | PROT_WRITE, MAP_PRIVATE, fileno(file), 0);
    assert(first != MAP_FAILED && memcmp(first, "content", 7) == 0);
    assert(second != MAP_FAILED && memcmp(second, "content", 7) == 0);
    dift_copy_mem_tags(second, first, 7);
    dift_move_mem_tags(second, first, 7);
    puts("no label memory is touched");
    return 0;
}
