// map_dift_pages makes a gap between tag ranges inaccessible when it holds no
// application range, so the kernel cannot hand out untagged memory there.
// Layout (XOR 0x70000000): apps at 0x10000000, 0x20000000 and 0x40000000, one
// MiB each, give tags at 0x60000000, 0x50000000 and 0x30000000. The gap
// [0x30100000, 0x50000000) holds the app at 0x40000000; [0x50100000,
// 0x60000000) holds none.
#define _GNU_SOURCE
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../src/dift_support.c"

static int free_at(uintptr_t address) {
    void *page = mmap((void *)address, 4096, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (page == MAP_FAILED) {
        assert(errno == EEXIST);
        return 0;
    }
    assert(page == (void *)address);
    assert(munmap(page, 4096) == 0);
    return 1;
}

static int reserved(uintptr_t start, uintptr_t end) {
    char line[256], want[64];
    snprintf(want, sizeof(want), "%lx-%lx ---p", (unsigned long)start, (unsigned long)end);
    FILE *maps = fopen("/proc/self/maps", "r");
    assert(maps != NULL);
    int found = 0;
    while (fgets(line, sizeof(line), maps))
        found |= strncmp(line, want, strlen(want)) == 0;
    fclose(maps);
    return found;
}

int main(void) {
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        // A gap the process already uses is left as it is.
        unsigned char *used = mmap((void *)0x58000000, 4096, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        assert(used == (void *)0x58000000);
        used[0] = 0x5a;
        map_dift_pages();
        assert(used[0] == 0x5a);
        assert(free_at(0x5c000000));
        _exit(0);
    }
    int status;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    map_dift_pages();
    assert(reserved(0x50100000, 0x60000000));
    assert(!free_at(0x50100000) && !free_at(0x5ffff000));
    assert(free_at(0x38000000));  // this gap holds an application range
    map_dift_pages();             // repeat initialization keeps the reservation
    assert(reserved(0x50100000, 0x60000000));
    return 0;
}
