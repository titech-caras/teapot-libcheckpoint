#include "early_stack_mapping.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
/* The early path must never enter allocator-backed stdio. */
void *__wrap_malloc(size_t n) { (void)n; abort(); }
FILE *__wrap_fopen(const char *p, const char *m) { (void)p; (void)m; abort(); }
int main(void) {
    uintptr_t start = 0, end = 0;
    assert(early_stack_mapping((uintptr_t)&start, &start, &end));
    assert(start <= (uintptr_t)&start && (uintptr_t)&start < end);
    assert(!early_stack_mapping(0, &start, &end));
    return 0;
}
