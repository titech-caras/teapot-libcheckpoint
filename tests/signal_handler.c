#define _GNU_SOURCE
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

#include "checkpoint.h"
#include "signal_handler.h"
#ifdef FAULT_SIGNAL_TEST
#include "fault_sites.h"
#include "runtime_contract.h"
extern const struct teapot_fault_site_table fault_test_table;
extern void fault_pc_first(uintptr_t);
extern void fault_copy_first(uintptr_t);
static bool expect_training;
static const struct libcheckpoint_contract_record fault_record = {
    .magic = LIBCHECKPOINT_CONTRACT_MAGIC, .version = LIBCHECKPOINT_CONTRACT_VERSION,
    .kind = LIBCHECKPOINT_CONTRACT_KIND_MODULE, .header_size = LIBCHECKPOINT_CONTRACT_HEADER_SIZE,
    .capabilities = LIBCHECKPOINT_CAPABILITY_FAULT_TRAINING, .fault_sites = &fault_test_table
};
#endif

#ifdef SIGNAL_TEST_ASAN
#include <sanitizer/asan_interface.h>
extern char __start_teapot_protected[], __stop_teapot_protected[];
#endif

scratchpad_t scratchpad;
uint64_t checkpoint_cnt;
volatile uint64_t in_restore_memlog;
static bool expect_redirect;

/* A fault may interrupt stdio or locale while their locks are held. Reject
 * calls to either diagnostic API anywhere on these signal test paths. */
int __wrap_fprintf(FILE *stream, const char *format, ...) {
    (void)stream;
    (void)format;
    abort();
}
char *__wrap_strsignal(int sig) {
    (void)sig;
    abort();
}

void restore_checkpoint_SIGSEGV(void) {
#ifdef FAULT_SIGNAL_TEST
    if (expect_training) _exit(teapot_fault_counter(0, 0) == 1 ? 0 : 10);
#endif
    sigset_t mask;
    if (expect_redirect && sigprocmask(SIG_SETMASK, NULL, &mask) == 0 &&
            sigismember(&mask, SIGINT) == 1 && sigismember(&mask, SIGILL) == 0)
        _exit(0);
    abort();
}
void restore_checkpoint_after_memlog(void) { abort(); }
void restore_checkpoint_memlog(void) { abort(); }

void signal_handler(int sig, siginfo_t *info, void *ucontext);

static uintptr_t *context_pc(ucontext_t *context) {
#if defined(__x86_64__)
    return (uintptr_t *)&context->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    return (uintptr_t *)&context->uc_mcontext.pc;
#else
    return (uintptr_t *)&context->uc_mcontext.__gregs[REG_PC];
#endif
}

static void check_contexts(void) {
    for (unsigned depth = 0; depth <= 2; depth++) {
        for (unsigned replay = 0; replay <= 1; replay++) {
            if (!depth && !replay)
                continue;
            ucontext_t context = {0};
            siginfo_t info = {.si_signo = SIGSEGV, .si_code = SEGV_MAPERR};
            sigemptyset(&context.uc_sigmask);
            sigaddset(&context.uc_sigmask, SIGINT);
            sigset_t mask = context.uc_sigmask;
            *context_pc(&context) = 0x400000;
            checkpoint_cnt = depth;
            in_restore_memlog = replay;
            signal_handler(SIGSEGV, &info, &context);
            assert(memcmp(&context.uc_sigmask, &mask, sizeof(mask)) == 0);
            assert(checkpoint_cnt == depth);
            assert(*context_pc(&context) == (replay ?
                   (uintptr_t)&restore_checkpoint_memlog :
                   (uintptr_t)&restore_checkpoint_SIGSEGV));
            if (replay) {
                uintptr_t top = (uintptr_t)scratchpad + SCRATCHPAD_SIZE;
#if defined(__x86_64__)
                uintptr_t sp = top - 2 * sizeof(uintptr_t);
                assert(context.uc_mcontext.gregs[REG_RSP] == sp);
                assert(*(uintptr_t *)sp ==
                       (uintptr_t)&restore_checkpoint_after_memlog);
                // RET enters the C continuation with the usual return-slot
                // offset, so its calls (including coverage) stay ABI-aligned.
                assert((sp + sizeof(uintptr_t)) % 16 == 8);
#elif defined(__aarch64__)
                assert(context.uc_mcontext.sp == top);
                assert(context.uc_mcontext.regs[30] ==
                       (uintptr_t)&restore_checkpoint_after_memlog);
#else
                assert(context.uc_mcontext.__gregs[2] == top);
                assert(context.uc_mcontext.__gregs[1] ==
                       (uintptr_t)&restore_checkpoint_after_memlog);
#endif
            }
        }
    }
}

static void illegal_instruction(void) {
    /* Exercise kernel fault delivery, not raise()'s SI_TKILL notification. */
#if defined(__x86_64__)
    __asm__ volatile("ud2");
#elif defined(__aarch64__)
    __asm__ volatile(".inst 0");
#elif defined(__riscv) && __riscv_xlen == 64
    __asm__ volatile(".word 0");
#else
#error "Unsupported signal-test architecture"
#endif
    abort();
}

static void check_default_forwarding(void) {
    const int signals[] = {SIGILL, SIGSEGV, SIGBUS, SIGFPE,
#ifdef TEAPOT_EXPERIMENTAL_AARCH64_BTI
        SIGTRAP,
#endif
    };
    for (unsigned state = 0; state < 3; ++state)
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
        pid_t child = fork();
        assert(child >= 0);
        if (child == 0) {
            struct rlimit limit = {0, 0};
            assert(setrlimit(RLIMIT_CORE, &limit) == 0);
            checkpoint_cnt = state;
            in_restore_memlog = state == 2;
            signal(signals[i], SIG_DFL);
            setup_signal_handler();
            raise(signals[i]);
            _exit(1);
        }
        int status;
        assert(waitpid(child, &status, 0) == child);
        assert(WIFSIGNALED(status));
        assert(WTERMSIG(status) == signals[i]);
    }
}

static void check_default_refault(void) {
    const int signals[] = {SIGILL, SIGSEGV, SIGBUS, SIGFPE};
    const int codes[] = {ILL_ILLOPC, SEGV_MAPERR, BUS_ADRERR, FPE_INTDIV};
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
        pid_t child = fork();
        assert(child >= 0);
        if (child == 0) {
            struct rlimit limit = {0, 0};
            assert(setrlimit(RLIMIT_CORE, &limit) == 0);
            checkpoint_cnt = 0;
            in_restore_memlog = false;
            signal(signals[i], SIG_DFL);
            setup_signal_handler();
            ucontext_t context = {0};
            siginfo_t info = {.si_signo = signals[i], .si_code = codes[i]};
            info.si_addr = (void *)0x1234000;
            *context_pc(&context) = 0x400000;
            /* A precise fault must return the unchanged context to the
             * kernel, not queue a new SI_TKILL that replaces its siginfo. */
            signal_handler(signals[i], &info, &context);
            assert(*context_pc(&context) == 0x400000);
            assert(info.si_addr == (void *)0x1234000 && info.si_code == codes[i]);
            struct sigaction action;
            assert(sigaction(signals[i], NULL, &action) == 0);
            assert(action.sa_handler == SIG_DFL);
            _exit(0);
        }
        int status;
        assert(waitpid(child, &status, 0) == child);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
}

static void stack_using_saved_handler(int sig) {
    volatile unsigned char work[32 * 1024];
    for (size_t i = 0; i < sizeof(work); i++)
        work[i] = (unsigned char)i;
    for (size_t i = 0; i < sizeof(work); i++)
        if (work[i] != (unsigned char)i)
            _exit(2);
    _exit(sig == SIGILL ? 0 : 3);
}

static void check_forwarding_stack_budget(void) {
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        struct rlimit limit = {0, 0};
        assert(setrlimit(RLIMIT_CORE, &limit) == 0);
        checkpoint_cnt = 0;
        in_restore_memlog = false;
        signal(SIGILL, stack_using_saved_handler);
        setup_signal_handler();
        stack_t stack;
        assert(sigaltstack(NULL, &stack) == 0);
        assert(!(stack.ss_flags & SS_DISABLE));
        assert(stack.ss_size >= 64 * 1024 + (size_t)SIGSTKSZ);
        illegal_instruction();
        _exit(1);
    }
    int status;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void check_signal_return(void) {
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        struct rlimit limit = {0, 0};
        assert(setrlimit(RLIMIT_CORE, &limit) == 0);
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGINT);
        assert(sigprocmask(SIG_SETMASK, &mask, NULL) == 0);
        expect_redirect = true;
        checkpoint_cnt = 1;
        setup_signal_handler();
        illegal_instruction();
        _exit(1);
    }
    int status;
    assert(waitpid(child, &status, 0) == child);
#ifdef TEAPOT_RISCV_LP64_PURE
    assert(WIFEXITED(status) && WEXITSTATUS(status) == LIBCHECKPOINT_RISCV_PURE_SIGILL_EXIT_STATUS);
#else
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
}

static volatile sig_atomic_t application_calls;
static volatile sig_atomic_t expected_signal_code;

static void user_fault_handler(int sig, siginfo_t *info, void *context) {
    assert(info && context && info->si_signo == sig);
    assert(info->si_code == expected_signal_code);
    assert(info->si_pid == getpid());
    if (info->si_code == SI_QUEUE)
        assert(info->si_value.sival_int == 1234);
    ++application_calls;
}

static void check_user_fault_signals(void) {
    const int signals[] = {SIGILL, SIGSEGV, SIGBUS, SIGFPE,
#ifdef TEAPOT_EXPERIMENTAL_AARCH64_BTI
        SIGTRAP,
#endif
    };
    setup_signal_handler();
    for (unsigned depth = 0; depth <= 2; ++depth) {
        for (unsigned replay = 0; replay <= 1; ++replay) {
            checkpoint_cnt = depth;
            in_restore_memlog = replay;
            for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
                struct sigaction action = {
                    .sa_sigaction = user_fault_handler, .sa_flags = SA_SIGINFO
                };
                sigemptyset(&action.sa_mask);
                assert(sigaction__teapot_wrapper__(signals[i], &action, NULL) == 0);
                sig_atomic_t before = application_calls;
                const int codes[] = {SI_TKILL, SI_USER, SI_QUEUE};
                for (unsigned kind = 0; kind < 3; ++kind) {
                    expected_signal_code = codes[kind];
                    if (kind == 0) assert(raise(signals[i]) == 0);
                    if (kind == 1) assert(kill(getpid(), signals[i]) == 0);
                    if (kind == 2) assert(sigqueue(getpid(), signals[i], (union sigval){.sival_int = 1234}) == 0);
                    assert(application_calls == before + kind + !(depth || replay));
                    assert(checkpoint_cnt == depth && in_restore_memlog == replay);
                    if (depth || replay) {
                        /* This isolated fixture stubs rollback assembly. The
                         * real checkpoint regression covers its resume stub. */
                        checkpoint_cnt = in_restore_memlog = 0;
                        sigset_t held;
                        sigemptyset(&held); sigaddset(&held, signals[i]);
                        teapot_pending_signals = 0;
                        assert(sigprocmask(SIG_UNBLOCK, &held, NULL) == 0);
                        assert(application_calls == before + kind + 1);
                        checkpoint_cnt = depth; in_restore_memlog = replay;
                    }
                }
                /* SIG_IGN is an application disposition even in replay. */
                assert(signal__teapot_wrapper__(signals[i], SIG_IGN) != SIG_ERR);
                assert(raise(signals[i]) == 0);
                assert(application_calls == before + 3);
                assert(checkpoint_cnt == depth && in_restore_memlog == replay);
            }
        }
    }
}

static const int fault_signal_numbers[] = {SIGSEGV, SIGILL, SIGBUS, SIGFPE,
#ifdef TEAPOT_EXPERIMENTAL_AARCH64_BTI
    SIGTRAP,
#endif
};
#define FAULT_SIGNALS (sizeof(fault_signal_numbers) / sizeof(fault_signal_numbers[0]))

/* A real fault of the kind, not a raise(). Returns if this CPU has none. */
static void cause_fault(int sig) {
    if (sig == SIGSEGV)
        *(volatile int *)8 = 1;
    if (sig == SIGILL)
        illegal_instruction();
    if (sig == SIGBUS) {
        FILE *file = tmpfile(); /* A page behind the end of a mapped file. */
        assert(file);
        volatile char *page = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fileno(file), 0);
        assert(page != MAP_FAILED);
        (void)*page;
    }
#if defined(__x86_64__)
    if (sig == SIGFPE)
        __asm__ volatile("xorl %%ecx, %%ecx\n\tdivl %%ecx" ::: "eax", "ecx", "edx", "cc");
#endif
#ifdef TEAPOT_EXPERIMENTAL_AARCH64_BTI
    if (sig == SIGTRAP)
        __asm__ volatile("brk #0");
#endif
}

static int disposition_child(int sig, teapot_signal_function setting, bool inherited, int part) {
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        const struct rlimit limit = {0, 0};
        assert(setrlimit(RLIMIT_CORE, &limit) == 0);
        alarm(10); /* An ignored fault must not repeat forever. */
        if (inherited) {
            signal(sig, setting);
            setup_signal_handler();
        } else {
            setup_signal_handler();
            assert(signal__teapot_wrapper__(sig, setting) != SIG_ERR);
        }
        struct sigaction kernel, program;
        assert(sigaction(sig, NULL, &kernel) == 0);
        assert(kernel.sa_sigaction == signal_handler);
        assert(sigaction__teapot_wrapper__(sig, NULL, &program) == 0);
        assert(program.sa_handler == setting && !(program.sa_flags & SA_SIGINFO));
        if (part == 0) { /* Somebody sends the signal. */
            int output[2];
            char byte;
            assert(pipe2(output, O_NONBLOCK) == 0 && dup2(output[1], STDERR_FILENO) >= 0);
            for (checkpoint_cnt = 0; checkpoint_cnt < 2; ++checkpoint_cnt) {
                assert(raise(sig) == 0);
                assert(kill(getpid(), sig) == 0);
                assert(sigqueue(getpid(), sig, (union sigval){0}) == 0);
            }
            assert(setting == SIG_IGN && (kernel.sa_flags & SA_RESTART));
            if (read(output[0], &byte, 1) != -1 || errno != EAGAIN) _exit(20); /* No message either. */
            _exit(0);
        }
        if (part == 1) { /* A fault on a wrong path. */
            sigset_t mask;
            sigemptyset(&mask);
            sigaddset(&mask, SIGINT);
            assert(sigprocmask(SIG_SETMASK, &mask, NULL) == 0);
            expect_redirect = true;
            checkpoint_cnt = 1;
        }
        cause_fault(sig);
        _exit(22);
    }
    int status;
    assert(waitpid(child, &status, 0) == child);
    return status;
}

/* The kernel keeps the runtime's handler whatever the program asks for. The
 * program sees its own setting, and outside a wrong path its effect. */
static void check_dispositions(void) {
    for (size_t i = 0; i < FAULT_SIGNALS; ++i)
        for (int ignore = 0; ignore <= 1; ++ignore)
            for (int inherited = 0; inherited <= 1; ++inherited) {
                const int sig = fault_signal_numbers[i];
                const teapot_signal_function setting = ignore ? SIG_IGN : SIG_DFL;
                int status = disposition_child(sig, setting, inherited, 0);
                if (ignore) assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
                else assert(WIFSIGNALED(status) && WTERMSIG(status) == sig);
                status = disposition_child(sig, setting, inherited, 1);
#if !defined(__x86_64__)
                if (sig == SIGFPE) { /* Divisions do not trap. */
                    assert(WIFEXITED(status) && WEXITSTATUS(status) == 22);
                    continue;
                }
#endif
                int expected = 0;
#ifdef TEAPOT_RISCV_LP64_PURE
                if (sig == SIGILL) expected = LIBCHECKPOINT_RISCV_PURE_SIGILL_EXIT_STATUS;
#endif
                assert(WIFEXITED(status) && WEXITSTATUS(status) == expected);
                /* Outside a wrong path, the kernel kills even if the fault is ignored. */
                status = disposition_child(sig, setting, inherited, 2);
                assert(WIFSIGNALED(status) && WTERMSIG(status) == sig);
            }
}

/* The program sees the mask that it set, the kernel never blocks a fault. */
static void expect_all_blocked(void) {
    sigset_t kernel, program;
    assert(sigprocmask(SIG_SETMASK, NULL, &kernel) == 0);
    assert(sigprocmask__teapot_wrapper__(SIG_SETMASK, NULL, &program) == 0);
    assert(sigismember(&kernel, SIGINT) == 1 && sigismember(&program, SIGINT) == 1);
    for (size_t i = 0; i < FAULT_SIGNALS; ++i)
        assert(sigismember(&kernel, fault_signal_numbers[i]) == 0 &&
               sigismember(&program, fault_signal_numbers[i]) == 1);
}

static void fault_on_wrong_path(void) {
    expect_all_blocked();
    expect_redirect = true;
    checkpoint_cnt = 1;
    cause_fault(SIGSEGV);
    _exit(22);
}

static void full_mask_handler(int sig) {
    expect_all_blocked();
    if (sig == SIGUSR2)
        fault_on_wrong_path();
    ++application_calls;
    if (application_calls == 1) { /* Waits until this handler returns. */
        assert(raise(SIGILL) == 0);
        assert(application_calls == 1);
    }
}

static sigjmp_buf outside_handler;
static void leaving_handler(int sig) {
    assert(sig == SIGSEGV);
    ++application_calls;
    siglongjmp(outside_handler, 1);
}

static void mask_child(int part) {
    sigset_t all, none, set;
    sigfillset(&all);
    sigemptyset(&none);
    struct sigaction action = {.sa_handler = full_mask_handler, .sa_mask = all};
    if (part == 0) { /* The program starts with all signals blocked. */
        assert(sigprocmask(SIG_SETMASK, &all, NULL) == 0);
        setup_signal_handler();
        fault_on_wrong_path();
    }
    setup_signal_handler();
    if (part == 1) { /* It blocks them itself. */
        assert(sigprocmask__teapot_wrapper__(SIG_BLOCK, &all, &set) == 0);
        assert(sigismember(&set, SIGSEGV) == 0 && sigismember(&set, SIGINT) == 0);
        fault_on_wrong_path();
    }
    if (part == 2) { /* A handler blocks them. */
        assert(sigaction__teapot_wrapper__(SIGUSR2, &action, NULL) == 0);
        raise(SIGUSR2);
    }
    if (part == 3) { /* The kernel kills for a blocked fault of the program. */
        assert(signal__teapot_wrapper__(SIGSEGV, leaving_handler) != SIG_ERR);
        assert(pthread_sigmask__teapot_wrapper__(SIG_SETMASK, &all, NULL) == 0);
        cause_fault(SIGSEGV);
    }
    _exit(23);
}

static void check_masks(void) {
    for (int part = 0; part <= 3; ++part) {
        pid_t child = fork();
        assert(child >= 0);
        if (child == 0) {
            const struct rlimit limit = {0, 0};
            assert(setrlimit(RLIMIT_CORE, &limit) == 0);
            mask_child(part);
        }
        int status;
        assert(waitpid(child, &status, 0) == child);
        if (part == 3) assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
        else assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }

    setup_signal_handler();
    sigset_t all, none, one, old;
    sigfillset(&all);
    sigemptyset(&none);
    errno = 0;
    assert(sigprocmask__teapot_wrapper__(12345, &all, NULL) == -1 && errno == EINVAL);
    errno = 0;
    assert(pthread_sigmask__teapot_wrapper__(12345, &all, NULL) == EINVAL && errno == 0);

    /* A sent signal waits for as long as the program blocks it, also when it
     * arrives on a wrong path, and then comes with its own information. */
    for (size_t i = 0; i < FAULT_SIGNALS; ++i) {
        const int sig = fault_signal_numbers[i];
        struct sigaction action = {.sa_sigaction = user_fault_handler, .sa_flags = SA_SIGINFO};
        assert(sigaction__teapot_wrapper__(sig, &action, NULL) == 0);
        sigemptyset(&one);
        sigaddset(&one, sig);
        for (checkpoint_cnt = 0; checkpoint_cnt < 2; ++checkpoint_cnt) {
            const sig_atomic_t before = application_calls;
            assert(sigprocmask__teapot_wrapper__(SIG_SETMASK, &all, NULL) == 0);
            assert(sigqueue(getpid(), sig, (union sigval){.sival_int = 1234}) == 0);
            assert(raise(sig) == 0); /* The kernel keeps only the first, too. */
            expect_all_blocked();
            const uint64_t depth = checkpoint_cnt;
            checkpoint_cnt = 0; /* The wrong path has ended. */
            assert(application_calls == before);
            expected_signal_code = SI_QUEUE;
            assert(sigprocmask__teapot_wrapper__(SIG_UNBLOCK, &one, &old) == 0);
            assert(application_calls == before + 1 && sigismember(&old, sig) == 1);
            assert(sigprocmask__teapot_wrapper__(SIG_SETMASK, &none, &old) == 0);
            assert(application_calls == before + 1);
            assert(sigismember(&old, sig) == 0 && sigismember(&old, SIGINT) == 1);
            checkpoint_cnt = depth;
        }
        checkpoint_cnt = 0;
    }

    /* The mask of a handler ends with the handler. */
    struct sigaction action = {.sa_handler = full_mask_handler, .sa_mask = all};
    assert(sigaction__teapot_wrapper__(SIGSEGV, &action, NULL) == 0);
    assert(sigaction__teapot_wrapper__(SIGILL, &action, NULL) == 0);
    application_calls = 0;
    assert(raise(SIGSEGV) == 0);
    assert(application_calls == 2);
    assert(sigprocmask__teapot_wrapper__(SIG_SETMASK, NULL, &old) == 0);
    assert(sigismember(&old, SIGSEGV) == 0 && sigismember(&old, SIGINT) == 0);

    /* Also if it leaves with siglongjmp: the next fault gets there again. */
    application_calls = 0;
    assert(signal__teapot_wrapper__(SIGSEGV, leaving_handler) == full_mask_handler);
    if (sigsetjmp(outside_handler, 1) < 1 || application_calls < 3)
        cause_fault(SIGSEGV);
    assert(application_calls == 3);
    assert(sigprocmask__teapot_wrapper__(SIG_SETMASK, NULL, &old) == 0);
    assert(sigismember(&old, SIGSEGV) == 0);
}

static void usr1_handler(int sig) {
    assert(sig == SIGUSR1);
    ++application_calls;
}

static void check_unmanaged_signal(void) {
    struct sigaction action = {.sa_handler = usr1_handler, .sa_flags = SA_RESTART};
    sigemptyset(&action.sa_mask);
    sigaddset(&action.sa_mask, SIGUSR2);
    assert(sigaction(SIGUSR1, &action, NULL) == 0);
    setup_signal_handler();
    struct sigaction actual;
    assert(sigaction(SIGUSR1, NULL, &actual) == 0);
    assert(actual.sa_handler == usr1_handler && (actual.sa_flags & SA_RESTART));
    assert(sigismember(&actual.sa_mask, SIGUSR2) == 1);
    raise(SIGUSR1);
    assert(application_calls == 1);

    /* Preserving an explicit handler must not special-case SIG_DFL either. */
    assert(signal(SIGUSR1, SIG_DFL) != SIG_ERR);
    setup_signal_handler();
    assert(sigaction(SIGUSR1, NULL, &actual) == 0);
    assert(actual.sa_handler == SIG_DFL);
}

static void replacement_handler(int sig) {
    assert(sig == SIGILL);
    ++application_calls;
}

static void info_handler(int sig, siginfo_t *info, void *context) {
    sigset_t mask;
    assert(sig == SIGILL && info->si_signo == SIGILL && context);
    assert(sigprocmask(SIG_SETMASK, NULL, &mask) == 0);
    assert(sigismember(&mask, SIGINT) == 1); /* interrupted mask */
    assert(sigismember(&mask, SIGUSR2) == 1); /* application sa_mask */
    assert(sigismember(&mask, SIGILL) == 0); /* SA_NODEFER */
    ++application_calls;
}

static void check_post_setup_registration(void) {
    signal(SIGILL, SIG_DFL);
    setup_signal_handler();
    assert(signal__teapot_wrapper__(SIGILL, replacement_handler) == SIG_DFL);
    assert(signal__teapot_wrapper__(SIGILL, SIG_IGN) == replacement_handler);
    assert(signal__teapot_wrapper__(SIGILL, replacement_handler) == SIG_IGN);
    struct sigaction actual, queried;
    assert(sigaction(SIGILL, NULL, &actual) == 0);
    assert(actual.sa_sigaction == signal_handler && (actual.sa_flags & SA_SIGINFO));
    assert(sigaction__teapot_wrapper__(SIGILL, NULL, &queried) == 0);
    assert(queried.sa_handler == replacement_handler);
    /* Repeat setup must not replace the saved handler with Teapot itself. */
    setup_signal_handler();
    raise(SIGILL);
    assert(application_calls == 1);

    sigset_t original, mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    assert(sigprocmask(SIG_SETMASK, &mask, &original) == 0);
    struct sigaction action = {
        .sa_sigaction = info_handler, .sa_flags = SA_SIGINFO | SA_NODEFER | SA_RESETHAND
    };
    sigemptyset(&action.sa_mask);
    sigaddset(&action.sa_mask, SIGUSR2);
    assert(sigaction__teapot_wrapper__(SIGILL, &action, &queried) == 0);
    assert(queried.sa_handler == replacement_handler);
    raise(SIGILL);
    assert(application_calls == 2);
    assert(sigaction__teapot_wrapper__(SIGILL, NULL, &queried) == 0);
    assert(queried.sa_handler == SIG_DFL);
    assert(sigprocmask(SIG_SETMASK, &original, NULL) == 0);

    /* A handler installed after startup must never receive a simulated fault. */
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        sigemptyset(&mask);
        sigaddset(&mask, SIGINT);
        assert(sigprocmask(SIG_SETMASK, &mask, NULL) == 0);
        assert(signal__teapot_wrapper__(SIGILL, replacement_handler) == SIG_DFL);
        expect_redirect = true;
        checkpoint_cnt = 1;
        illegal_instruction();
        _exit(1);
    }
    int status;
    assert(waitpid(child, &status, 0) == child);
#ifdef TEAPOT_RISCV_LP64_PURE
    assert(WIFEXITED(status) && WEXITSTATUS(status) == LIBCHECKPOINT_RISCV_PURE_SIGILL_EXIT_STATUS);
#else
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
}

int main(int argc, char **argv) {
    assert(argc == 2);
#ifdef FAULT_SIGNAL_TEST
    if (!strcmp(argv[1], "training")) {
        assert(setenv("TEAPOT_FAULT_ADAPTATION", "1", 1) == 0);
        teapot_fault_registry_initialize(&fault_record, &fault_record + 1);
        for (int copied = 0; copied < 2; ++copied) {
            pid_t child = fork(); assert(child >= 0);
            if (!child) {
                expect_training = true; checkpoint_cnt = 1;
                setup_signal_handler();
                (copied ? fault_copy_first : fault_pc_first)(0); _exit(11);
            }
            int status; assert(waitpid(child, &status, 0) == child);
            assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }
        return 0;
    }
#endif
#ifdef SIGNAL_TEST_ASAN
    /* As at startup, the protected state is poisoned before the handlers are
     * installed; ASan's interceptors then reject any access through them. */
    __asan_poison_memory_region(__start_teapot_protected,
                                __stop_teapot_protected - __start_teapot_protected);
#endif
    if (strcmp(argv[1], "context") == 0)
        check_contexts();
    else if (strcmp(argv[1], "forward") == 0) {
        check_default_forwarding();
        check_default_refault();
        check_forwarding_stack_budget();
    } else if (strcmp(argv[1], "redirect") == 0)
        check_signal_return();
    else if (strcmp(argv[1], "registration") == 0)
        check_post_setup_registration();
    else if (strcmp(argv[1], "dispositions") == 0)
        check_dispositions();
    else if (strcmp(argv[1], "masks") == 0)
        check_masks();
    else if (strcmp(argv[1], "unmanaged") == 0)
        check_unmanaged_signal();
    else if (strcmp(argv[1], "user-faults") == 0)
        check_user_fault_signals();
    else
        return 1;
    return 0;
}
