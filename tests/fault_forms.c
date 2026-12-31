/* A wrong path that accesses memory which is not there goes on as if the memory
 * held 0. For every form of access in fault_forms.S the CPU gives the answer:
 * once with an address of zeros on the right path, then with bad addresses on
 * a wrong path. Registers, flags and the red zone must be the same. */
#define _GNU_SOURCE
#undef NDEBUG
#include "checkpoint.h"
#include "fault_forms.h"
#include "nested_policy.h"
#include "signal_handler.h"

#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

struct registers {
    uint64_t rax, rbx, rcx, rdx, r8, r9, flags, stack, done, unused;
    uint64_t xmm9[2], ymm0[4], ymm1[4];
};
_Static_assert(offsetof(struct registers, done) == FAULT_FORMS_DONE &&
               offsetof(struct registers, xmm9) == FAULT_FORMS_XMM9 &&
               offsetof(struct registers, ymm1) == FAULT_FORMS_YMM1, "fault_forms.h");
struct form {
    const char *name, *access;
    int kind, expected;
};

extern const struct form fault_forms[], fault_forms_end[], fault_forms_avx_end[];
extern void fault_forms_run(const void *access, int wrong_path);
extern uintptr_t checkpoint_target_metadata[];
struct registers fault_forms_in, fault_forms_out;
int fault_forms_avx;
#ifdef COVERAGE
uint32_t __guard_start__teapot__[1], __guard_end__teapot__[1];
#endif

#ifdef ENABLE_HASHED_NESTED
static struct teapot_nested_site branch_site;
#else
static uint32_t branch_site;
#endif

/* The signal arrives while the handler of the fault still runs, so the kernel
 * delivers it where the handler returns to: at the first instruction of the copy. */
static volatile sig_atomic_t send_signal, sent, sent_at_copy, received, received_on_wrong_path;
extern bool __real_teapot_fc_try(int sig, siginfo_t *info, void *context);
bool __wrap_teapot_fc_try(int sig, siginfo_t *info, void *context) {
    const greg_t before = ((ucontext_t *)context)->uc_mcontext.gregs[REG_RIP];
    const bool handled = __real_teapot_fc_try(sig, info, context);
    if (handled && send_signal) {
        const greg_t now = ((ucontext_t *)context)->uc_mcontext.gregs[REG_RIP];
        sent++;
        sent_at_copy += now < before || now > before + 15;
        raise(SIGUSR1);
    }
    return handled;
}
static void on_signal(int sig) {
    (void)sig;
    received++;
    received_on_wrong_path |= checkpoint_cnt != 0;
}

#ifdef TEST_NO_EXECUTABLE_MEMORY
/* A system that refuses executable memory: the runtime must not start. */
extern int __real_mprotect(void *address, size_t size, int protection);
int __wrap_mprotect(void *address, size_t size, int protection) {
    if (!(protection & PROT_EXEC))
        return __real_mprotect(address, size, protection);
    errno = EACCES;
    return -1;
}
#endif

static struct registers run(const struct form *form, uint64_t address, uint64_t flags, int wrong_path) {
    fault_forms_in = (struct registers){ .rax = address, .rbx = 0x1111222233334444, .rdx = 0x8899aabbccddeeff,
        .r9 = 0x7fffffffffffffff, .flags = flags | 0x202,
        .ymm0 = { 0x3ff8000000000000, 0x4008000012345678, 0x1020304050607080, 0x8000000000000001 },
        .ymm1 = { 0xc0490fdb40490fdb, 0xff00ff0011223344, 0x0123456789abcdef, 0x7fc000003f800000 } };
    memset(&fault_forms_out, 0, sizeof(fault_forms_out));
    memset(&branch_site, 0, sizeof(branch_site));
    fault_forms_run(form->access, wrong_path);
    assert(checkpoint_cnt == 0);
    return fault_forms_out;
}

static int failures;
static void same(const struct form *form, uint64_t address, const char *what, uint64_t seen, uint64_t expected) {
    if (seen == expected)
        return;
    failures++;
    printf("%s at %#lx: %s is %#lx, not %#lx\n", form->name, (unsigned long)address, what,
           (unsigned long)seen, (unsigned long)expected);
}

/* A register that the instruction leaves alone holds what depends on the address. */
static uint64_t moved(uint64_t after, uint64_t zeros, uint64_t address) { return after == zeros ? address : after; }

static void check(const struct form *form, uint64_t *zeros, uint64_t bad, uint64_t flags) {
    const uint64_t arithmetic = 0x8d5; /* OF SF ZF AF PF CF */
    memset(zeros, 0, 64);
    struct registers expected = { 0 };
    if (form->expected == FAULT_FORM_GOES_ON) {
        expected = run(form, (uintptr_t)zeros, flags, 0);
        assert(expected.done && expected.stack == FAULT_FORMS_RED_ZONE);
    }
    const struct registers seen = run(form, bad, flags, 1);
    same(form, bad, "the end of the path", seen.done, expected.done);
    if (!expected.done || !seen.done)
        return;
    same(form, bad, "rax", seen.rax, moved(expected.rax, (uintptr_t)zeros, bad));
    same(form, bad, "rcx", seen.rcx - expected.rcx, bad - (uintptr_t)zeros);
    same(form, bad, "rbx", seen.rbx, expected.rbx);
    same(form, bad, "rdx", seen.rdx, expected.rdx);
    same(form, bad, "r8", seen.r8, (bad - 16) >> 3);
    same(form, bad, "r9", seen.r9, expected.r9);
    same(form, bad, "flags", seen.flags & arithmetic, expected.flags & arithmetic);
    same(form, bad, "red zone", seen.stack, expected.stack);
    for (int i = 0; i < 2; i++)
        same(form, bad, "xmm9", seen.xmm9[i], expected.xmm9[i]);
    for (int i = 0; i < 4; i++) {
        same(form, bad, "ymm0", seen.ymm0[i], expected.ymm0[i]);
        same(form, bad, "ymm1", seen.ymm1[i], expected.ymm1[i]);
    }
}

int main(int argc, char **argv) {
    assert(argc == 2);
    static uint64_t zeros[8] __attribute__((aligned(64)));
    checkpoint_target_metadata[CHECKPOINT_TARGET_BRANCH_COUNTER_ADDR / 8] = (uintptr_t)&branch_site;
    libcheckpoint_enabled = true;
    setup_signal_handler();
    fault_forms_avx = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("bmi2") &&
        __builtin_cpu_supports("fma") && __builtin_cpu_supports("lzcnt");
    if (!strcmp(argv[1], "signal")) {
        const struct sigaction action = { .sa_handler = on_signal };
        assert(sigaction__teapot_wrapper__(SIGUSR1, &action, NULL) == 0);
        send_signal = 1;
    }
    const struct form *end = fault_forms_avx ? fault_forms_avx_end : fault_forms_end;
    int forms = 0;
    for (const struct form *form = fault_forms; form < end; form++, forms++)
        /* Not mapped; not canonical. The second time, the copy is there already. */
        for (unsigned i = 0; i < 8; i++) {
            check(form, zeros, i & 1 ? 0x1122334455660040 : 0x40, i & 2 ? 0x8d5 : i & 4 ? 1 : 0);
            /* Each signal once, and not before the path has ended. */
            assert(received == sent && !received_on_wrong_path);
        }
    printf("%d forms, %d signals, %d of them at a copy, %d failures\n",
           forms, (int)sent, (int)sent_at_copy, failures);
    assert(!send_signal || sent_at_copy > 0);
    return failures != 0;
}
