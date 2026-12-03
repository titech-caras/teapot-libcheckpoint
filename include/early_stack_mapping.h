#pragma once

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <unistd.h>

/* This runs before ASan's preinit. Stdio/malloc may initialize ASan and call
 * an instrumented executable export before its shadow has been mapped. */
static int early_stack_mapping(uintptr_t address, uintptr_t *start, uintptr_t *end) {
    long fd = syscall(SYS_openat, AT_FDCWD, "/proc/self/maps", O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0)
        return 0;
    char buffer[1024];
    uintptr_t low = 0, high = 0;
    int part = 0, found = 0;
    long count;
    while (!found) {
        count = syscall(SYS_read, fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        for (long i = 0; i < count; ++i) {
            unsigned char ch = buffer[i];
            if (ch == '\n') {
                low = high = 0;
                part = 0;
            } else if (part < 2) {
                unsigned digit = ch >= '0' && ch <= '9' ? ch - '0' :
                    ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : 16;
                if (digit < 16) {
                    if (part == 0) low = (low << 4) | digit;
                    else high = (high << 4) | digit;
                } else if (ch == '-' && part == 0) {
                    part = 1;
                } else {
                    part = 2;
                    if (low <= address && address < high) {
                        *start = low;
                        *end = high;
                        found = 1;
                        break;
                    }
                }
            }
        }
    }
    syscall(SYS_close, fd);
    return found;
}
