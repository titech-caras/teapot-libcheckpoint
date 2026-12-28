/* The mapping calls of a program and the runtime's memory. The source is
 * included for its arithmetic; the wrappers run against the real kernel. */
#include "../src/shadow_mapping.c"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>

static size_t page;
static unsigned char *owned, *other;
static unsigned refusals;
static int *kernel_calls;

/* Record the labels that a file mapping gets; this test maps no label memory. */
static struct { void *address; unsigned tag; size_t length; } tagged[4];
static unsigned tag_calls;
void dift_set_mem_tags(void *address, unsigned char tag, size_t length) {
    if (tag_calls < 4) {
        tagged[tag_calls].address = address;
        tagged[tag_calls].tag = tag;
        tagged[tag_calls].length = length;
    }
    ++tag_calls;
}

int __real_mprotect(void *, size_t, int);
int __wrap_mprotect(void *p, size_t n, int prot) { ++*kernel_calls; return __real_mprotect(p, n, prot); }
int __real_pkey_mprotect(void *, size_t, int, int);
int __wrap_pkey_mprotect(void *p, size_t n, int prot, int key) {
    ++*kernel_calls; return __real_pkey_mprotect(p, n, prot, key);
}
int __real_munmap(void *, size_t);
int __wrap_munmap(void *p, size_t n) { ++*kernel_calls; return __real_munmap(p, n); }
void *__real_mmap(void *, size_t, int, int, int, off_t);
void *__wrap_mmap(void *p, size_t n, int prot, int flags, int fd, off_t offset) {
    if (kernel_calls) ++*kernel_calls;
    return __real_mmap(p, n, prot, flags, fd, offset);
}
void *__real_mremap(void *, size_t, size_t, int, ...);
void *__wrap_mremap(void *p, size_t old_size, size_t new_size, int flags, ...) {
    va_list args;
    va_start(args, flags);
    void *destination = va_arg(args, void *);
    va_end(args);
    ++*kernel_calls;
    return __real_mremap(p, old_size, new_size, flags, destination);
}

#define ANONYMOUS (MAP_PRIVATE | MAP_ANONYMOUS)
#define READ_WRITE (PROT_READ | PROT_WRITE)
enum { CALLS = 11 };
static void call(unsigned which, void *p, size_t n) {
    switch (which) {
    case 0: mprotect__teapot_wrapper__(p, n, PROT_READ); break;
    case 1: munmap__teapot_wrapper__(p, n); break;
    case 2: pkey_mprotect__teapot_wrapper__(p, n, PROT_READ, -1); break;
    case 3: mmap__teapot_wrapper__(p, n, READ_WRITE, ANONYMOUS | MAP_FIXED, -1, 0); break;
    case 4: mmap64__teapot_wrapper__(p, n, READ_WRITE, ANONYMOUS | MAP_FIXED, -1, 0); break;
    case 5: mremap__teapot_wrapper__(p, n, page, MREMAP_MAYMOVE); break;
    case 6: mremap__teapot_wrapper__(p, n, page, MREMAP_MAYMOVE | MREMAP_DONTUNMAP, NULL); break;
    case 7: mremap__teapot_wrapper__(other, page, n, MREMAP_MAYMOVE | MREMAP_FIXED, p); break;
    case 8: mremap__teapot_wrapper__(other, page, n, MREMAP_MAYMOVE | MREMAP_FIXED | MREMAP_DONTUNMAP, p); break;
    case 9: mmap__teapot_wrapper__(p, n, READ_WRITE, ANONYMOUS | MAP_FIXED | MAP_HUGETLB, -1, 0); break;
    case 10: mmap__teapot_wrapper__(p, n, PROT_READ, MAP_PRIVATE | MAP_FIXED, 0, 0); break;
    default: assert(0);
    }
}

static void refused(unsigned which, void *p, size_t n) {
    int output[2];
    assert(!pipe(output));
    *kernel_calls = 0;
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        const struct rlimit limit = {0, 0};
        assert(dup2(output[1], STDERR_FILENO) == STDERR_FILENO && !setrlimit(RLIMIT_CORE, &limit));
        call(which, p, n);
        _exit(99);
    }
    close(output[1]);
    char message[256] = {0};
    assert(read(output[0], message, sizeof(message) - 1) > 0);
    close(output[0]);
    int status;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    assert(strstr(message, "runtime-owned shadow/protected memory"));
    assert(*kernel_calls == 0);
    ++refusals;
}

static uint64_t next_random(void) {
    static uint64_t x = 88172645463325252u;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    return x;
}

/* The kernel's rule: a mapping of huge pages begins at a multiple of the page
 * size, and its part of the request is rounded up to that size. */
static void check_rounding(void) {
    static const int huge_shifts[] = {16, 21, 25, 29, 30, 34};
    unsigned rounded = 0;
    for (unsigned i = 0; i < 300000; ++i) {
        const uintptr_t huge = (uintptr_t)1 << huge_shifts[i % 6];
        uintptr_t begin = next_random() % (UINT64_C(1) << 46), length;
        begin = i & 8 ? begin & -huge : begin & -(uintptr_t)page;
        length = i & 16 ? next_random() % (3 * huge) + 1 : next_random() % (8 * page) + 1;
        const uintptr_t end = begin + length, result = rounded_end(begin, end, 1);
        assert(result >= end && result % page == 0 && result - end < UINT64_C(1) << 34);
        assert(rounded_end(begin, end, 0) == (end + page - 1) / page * page);
        const uintptr_t first = (begin + huge - 1) & -huge;
        if (first < end) {
            assert(result >= ((end + huge - 1) & -huge));
            ++rounded;
        }
    }
    assert(rounded > 100000);
    assert(rounded_end(0, page, 1) == UINT64_C(1) << 34);
    assert(rounded_end(page, 2 * page, 1) == 2 * page);
    assert(rounded_end(page, UINTPTR_MAX, 1) == UINTPTR_MAX);
}

#define SAME(type, direct, wrapped) do {                                 \
    errno = E2BIG; type first = (direct); int first_errno = errno;        \
    errno = E2BIG; type second = (wrapped);                               \
    assert(first == second && errno == first_errno);                      \
} while (0)

int main(void) {
    page = (size_t)getpagesize();
    kernel_calls = __real_mmap(NULL, page, READ_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    assert(kernel_calls != MAP_FAILED);
    check_rounding();

    /* Pages 0 to 7 of a block aligned to 32 MiB; pages 2 and 4 are owned. */
    const size_t block = 32 << 20;
    unsigned char *arena = mmap(NULL, 2 * block, PROT_NONE, ANONYMOUS | MAP_NORESERVE, -1, 0);
    assert(arena != MAP_FAILED);
    unsigned char *base = (unsigned char *)(((uintptr_t)arena + block - 1) & -block);
    assert(mmap(base, 8 * page, READ_WRITE, ANONYMOUS | MAP_FIXED, -1, 0) == base);
    memset(base, 0x5a, 8 * page);
    owned = base + 2 * page;
    other = base + 6 * page;
    teapot_shadow_register_owned((uintptr_t)owned, (uintptr_t)(owned + page), 1);
    teapot_shadow_register_owned((uintptr_t)(owned + 2 * page), (uintptr_t)(owned + 3 * page), 0);
    teapot_shadow_register_owned(5, 5, 1);
    assert(teapot_shadow_registry_count == 2);
    assert(teapot_shadow_registry[0].normal_rw_dift && !teapot_shadow_registry[1].normal_rw_dift);

    for (unsigned which = 0; which < CALLS; ++which) {
        refused(which, owned, page);
        refused(which, owned + 1, 1); /* Part of a page. */
        refused(which, owned - page, page + 1);
        refused(which, owned, SIZE_MAX);
        refused(which, &teapot_shadow_registry_count, 1); /* A protected variable. */
        refused(which, (void *)((uintptr_t)owned | UINT64_C(0x5a) << 56), page);
        refused(which, (void *)((uintptr_t)owned | UINT64_C(0x5a5a) << 48), page);
    }
    refused(5, owned, 0); /* A second mapping of the same pages. */
    /* Page 0 is a multiple of every huge page up to 32 MiB: with one of them,
     * the kernel would go on behind the end of the request. */
    refused(5, base, page);
    refused(7, base, page);
    refused(9, base, page);
    refused(10, base, page);

    /* Everything else has the result of the system call and its errno. */
    for (unsigned char *p = base; p <= owned + page; p += 3 * page) {
        SAME(int, mprotect(p, page, PROT_READ), mprotect__teapot_wrapper__(p, page, PROT_READ));
        SAME(int, pkey_mprotect(p, page, READ_WRITE, -1), pkey_mprotect__teapot_wrapper__(p, page, READ_WRITE, -1));
        SAME(int, pkey_mprotect(p, page, PROT_READ, INT32_MAX), pkey_mprotect__teapot_wrapper__(p, page, PROT_READ, INT32_MAX));
        SAME(int, mprotect(p + 1, 1, PROT_READ), mprotect__teapot_wrapper__(p + 1, 1, PROT_READ));
        SAME(int, munmap(p, 0), munmap__teapot_wrapper__(p, 0));
    }
    SAME(int, munmap(MAP_FAILED, page), munmap__teapot_wrapper__(MAP_FAILED, page));
    SAME(int, munmap(NULL, page), munmap__teapot_wrapper__(NULL, page));
    SAME(void *, mremap(other, page, page, MREMAP_FIXED, other + page),
         mremap__teapot_wrapper__(other, page, page, MREMAP_FIXED, other + page));
    SAME(void *, mremap(other, page, page, MREMAP_MAYMOVE | 0x40000000),
         mremap__teapot_wrapper__(other, page, page, MREMAP_MAYMOVE | 0x40000000));
    SAME(void *, mmap(base + page, page, READ_WRITE, ANONYMOUS | MAP_FIXED, -1, 0),
         mmap__teapot_wrapper__(base + page, page, READ_WRITE, ANONYMOUS | MAP_FIXED, -1, 0));
    SAME(void *, mmap(base, page, READ_WRITE, ANONYMOUS | MAP_FIXED, -1, 0),
         mmap64__teapot_wrapper__(base, page, READ_WRITE, ANONYMOUS | MAP_FIXED, -1, 0));
#ifdef MAP_FIXED_NOREPLACE
    SAME(void *, mmap(owned, page, READ_WRITE, ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0),
         mmap__teapot_wrapper__(owned, page, READ_WRITE, ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0));
    assert(*owned == 0x5a);
#endif
    /* An address without MAP_FIXED is a wish; the runtime itself is not checked. */
    errno = E2BIG;
    unsigned char *free_page = mmap__teapot_wrapper__(owned, page, READ_WRITE, ANONYMOUS, -1, 0);
    assert(free_page != MAP_FAILED && free_page != owned && errno == E2BIG);
    assert(!mprotect(owned, page, PROT_READ) && !mprotect(owned, page, READ_WRITE));
    /* Move the page between the owned ones out, and one back in. */
    base[3 * page] = 0x41;
    unsigned char *moved = mremap__teapot_wrapper__(base + 3 * page, page, 2 * page, MREMAP_MAYMOVE);
    assert(moved != MAP_FAILED && *moved == 0x41 && errno == E2BIG);
    assert(mremap__teapot_wrapper__(moved, 2 * page, page, MREMAP_MAYMOVE | MREMAP_FIXED, base + 3 * page) == base + 3 * page);
    assert(base[3 * page] == 0x41 && *owned == 0x5a && owned[2 * page] == 0x5a && errno == E2BIG);
    assert(!munmap__teapot_wrapper__(free_page, page));

    /* A file mapping is input: its file bytes are attacker data, the rest of the mapping is not. */
    assert(tag_calls == 0);
    int file = memfd_create("input", 0);
    assert(file >= 0 && !ftruncate(file, (off_t)page + 10));
    for (unsigned wide = 0; wide < 2; ++wide) for (unsigned second = 0; second < 2; ++second) {
        size_t bytes = second ? 10 : page + 10, length = 2 * page - second * page;
        tag_calls = 0; errno = E2BIG;
        char *via = wide ? mmap64__teapot_wrapper__(NULL, length, PROT_READ, MAP_PRIVATE, file, (off64_t)(second * page))
                         : mmap__teapot_wrapper__(NULL, length, PROT_READ, MAP_PRIVATE, file, (off_t)(second * page));
        assert(via != MAP_FAILED && errno == E2BIG && tag_calls == 2);
        assert(tagged[0].address == via && tagged[0].tag == 1 && tagged[0].length == bytes);
        assert(tagged[1].address == via + bytes && tagged[1].tag == 0 && tagged[1].length == length - bytes);
        assert(!munmap(via, length));
    }
    tag_calls = 0;
    SAME(void *, mmap(NULL, page, PROT_READ, MAP_PRIVATE, -1, 0),
         mmap__teapot_wrapper__(NULL, page, PROT_READ, MAP_PRIVATE, -1, 0));
    assert(errno == EBADF && tag_calls == 0);
    printf("PASS: %u refusals, all other calls unchanged\n", refusals);
    return 0;
}
