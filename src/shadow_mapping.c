#define _GNU_SOURCE
#define _LARGEFILE64_SOURCE
#include "shadow_mapping.h"
#include "config.h"
#include "dift_support.h"
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef MREMAP_DONTUNMAP
#define MREMAP_DONTUNMAP 4
#endif

struct teapot_shadow_range teapot_shadow_registry[TEAPOT_SHADOW_REGISTRY_CAPACITY]
    LIBCHECKPOINT_PROTECTED_SECTION_ALIGNED(8);
uint64_t teapot_shadow_registry_count LIBCHECKPOINT_PROTECTED_SECTION_ALIGNED(8);
uint64_t teapot_shadow_mapping_ready LIBCHECKPOINT_PROTECTED_SECTION_ALIGNED(8);
LIBCHECKPOINT_ASSERT_PROTECTED(teapot_shadow_registry);
LIBCHECKPOINT_ASSERT_PROTECTED(teapot_shadow_registry_count);
LIBCHECKPOINT_ASSERT_PROTECTED(teapot_shadow_mapping_ready);

/* The bss section is absent in a standalone wrapper fixture. Real runtime
 * archives define both; the registry itself makes protected nonempty. */
extern char __start_teapot_protected[], __stop_teapot_protected[];
extern char __start_teapot_protected_bss[] __attribute__((weak));
extern char __stop_teapot_protected_bss[] __attribute__((weak));

static __attribute__((noreturn)) void refuse_mapping(void) {
    /* A program may call a wrapper during simulation: no stdio, no allocation. */
    static const char message[] = "Teapot: mapping API refuses runtime-owned shadow/protected memory\n";
    (void)!write(STDERR_FILENO, message, sizeof(message) - 1);
    abort();
}

void teapot_shadow_register_owned(uintptr_t start, uintptr_t end, int rw_dift) {
    if (start >= end) return;
    uint64_t count = teapot_shadow_registry_count;
    if (count >= TEAPOT_SHADOW_REGISTRY_CAPACITY) refuse_mapping();
    teapot_shadow_registry[count] = (struct teapot_shadow_range){start, end, !!rw_dift};
    /* Publish a complete record, never a count naming uninitialized bounds. */
    __atomic_store_n(&teapot_shadow_registry_count, count + 1, __ATOMIC_RELEASE);
}

/* The end of what the kernel changes for a request of [begin, end). With huge
 * pages, mmap and mremap round the length up to the page size, but only for a
 * mapping that begins at a multiple of it. So the largest power of two that
 * has a multiple in the range is a bound for the page size, as is 16 GiB, the
 * largest huge page of all architectures. */
static uintptr_t rounded_end(uintptr_t begin, uintptr_t end, int huge_pages) {
    uintptr_t unit = (uintptr_t)getpagesize();
    if (huge_pages) {
        uintptr_t largest = (uintptr_t)1 << (63 - __builtin_clzl((begin - 1) ^ (end - 1)));
        if (largest > unit) unit = largest < (UINT64_C(1) << 34) ? largest : UINT64_C(1) << 34;
    }
    return end > UINTPTR_MAX - (unit - 1) ? UINTPTR_MAX : (end + unit - 1) & ~(unit - 1);
}

static int touches_owned(uintptr_t begin, size_t length, int huge_pages) {
    uintptr_t end = length > UINTPTR_MAX - begin ? UINTPTR_MAX : begin + length;
    end = rounded_end(begin, end, huge_pages);
    begin &= ~((uintptr_t)getpagesize() - 1);
#define OVERLAPS(first, last) (begin < (uintptr_t)(last) && (uintptr_t)(first) < end)
    if (OVERLAPS(__start_teapot_protected, __stop_teapot_protected) ||
        OVERLAPS(__start_teapot_protected_bss, __stop_teapot_protected_bss))
        return 1;
    uint64_t count = __atomic_load_n(&teapot_shadow_registry_count, __ATOMIC_ACQUIRE);
    for (uint64_t i = 0; i < count && i < TEAPOT_SHADOW_REGISTRY_CAPACITY; ++i)
        if (OVERLAPS(teapot_shadow_registry[i].start, teapot_shadow_registry[i].end))
            return 1;
#undef OVERLAPS
    return 0;
}

/* huge_pages: the kernel may round the length up to a huge page. */
static void check_mapping(const void *address, size_t length, int huge_pages) {
    if (!length) return;
    /* The kernel may ignore a tag in the upper bits: 8 bits on AArch64, with
     * LAM57 and with a PMLEN of 7, 16 bits with LAM48 and a PMLEN of 16. An
     * address without a tag is the same in at least one of the two forms. */
    if (touches_owned((uintptr_t)address & (UINT64_MAX >> 8), length, huge_pages) ||
        touches_owned((uintptr_t)address & (UINT64_MAX >> 16), length, huge_pages))
        refuse_mapping();
}

/* These symbols are bound only by Teapot's identity-based application import
 * rewrite. This runtime object is never rewritten: its original libc symbols
 * remain original, so internal report/BTI/MTE permission changes do not recurse
 * or acquire a blanket exemption usable by application calls. */
int mprotect__teapot_wrapper__(void *address, size_t length, int protection) {
    check_mapping(address, length, 0);
    return mprotect(address, length, protection);
}

int pkey_mprotect__teapot_wrapper__(void *address, size_t length, int protection, int key) {
    check_mapping(address, length, 0);
    return pkey_mprotect(address, length, protection, key);
}

int munmap__teapot_wrapper__(void *address, size_t length) {
    check_mapping(address, length, 0);
    return munmap(address, length);
}

void *mremap__teapot_wrapper__(void *old, size_t old_size, size_t new_size, int flags, ...) {
    void *destination = NULL;
    if (flags & (MREMAP_FIXED | MREMAP_DONTUNMAP)) {
        va_list args;
        va_start(args, flags);
        destination = va_arg(args, void *);
        va_end(args);
    }
    /* An old size of 0 asks for a second mapping of the same pages. */
    check_mapping(old, old_size ? old_size : 1, 1);
    if (flags & MREMAP_FIXED) check_mapping(destination, new_size, 1);
    return mremap(old, old_size, new_size, flags, destination);
}

/* A file mapping is program input, like read. The rest of its last page has no file bytes. */
static void tag_file_mapping(void *address, size_t length, int flags, int fd, off64_t offset) {
    struct stat64 file;
    if (address == MAP_FAILED || (flags & MAP_ANONYMOUS)) return;
    int saved_errno = errno;
    if (fstat64(fd, &file) == 0) {
        size_t bytes = file.st_size > offset ? (size_t)(file.st_size - offset) : 0;
        if (bytes > length) bytes = length;
        dift_set_mem_tags(address, TAG_ATTACKER, bytes);
        dift_set_mem_tags((char *)address + bytes, 0, length - bytes);
    }
    errno = saved_errno;
}

/* Without MAP_FIXED, the kernel takes free addresses. A file can be on hugetlbfs. */
void *mmap__teapot_wrapper__(void *address, size_t length, int protection, int flags,
                            int fd, off_t offset) {
    if (flags & MAP_FIXED)
        check_mapping(address, length, (flags & MAP_HUGETLB) || !(flags & MAP_ANONYMOUS));
    void *result = mmap(address, length, protection, flags, fd, offset);
    tag_file_mapping(result, length, flags, fd, offset);
    return result;
}

_Static_assert(sizeof(off_t) == sizeof(off64_t), "mmap and mmap64 are the same call");
void *mmap64__teapot_wrapper__(void *, size_t, int, int, int, off64_t)
    __attribute__((alias("mmap__teapot_wrapper__")));
