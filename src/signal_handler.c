#define _GNU_SOURCE
#include "signal_handler.h"
#include "checkpoint.h"
#include "fault_sites.h"
#include "fault_continue.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#ifdef TEAPOT_EXPERIMENTAL_AARCH64_BTI
/* Weak so the standalone signal tests and ordinary runtime users need not
 * link/enable the experimental backend. Rewritten BTI inputs require its
 * strong initialization symbol explicitly. */
extern bool teapot_aarch64_bti_signal(int, siginfo_t *, void *) __attribute__((weak));
extern bool teapot_aarch64_pac_signal(int, siginfo_t *, void *) __attribute__((weak));
#endif

// Older libc headers predate this Linux auxiliary-vector entry.
#ifndef AT_MINSIGSTKSZ
#define AT_MINSIGSTKSZ 51
#endif
// glibc leaves this Linux sigaltstack flag to <linux/signal.h>.
#ifndef SS_AUTODISARM
#define SS_AUTODISARM (1U << 31)
#endif

extern uintptr_t checkpoint_target_metadata[];

struct saved_signal_action {
    struct sigaction action;
    bool valid;
};

/* Read by the handler during simulation: protected like the runtime state. */
static struct saved_signal_action saved_signal_actions[NSIG] LIBCHECKPOINT_PROTECTED_SECTION;
LIBCHECKPOINT_ASSERT_PROTECTED(saved_signal_actions);

/* The saved actions and signals are poisoned like the rest of the protected
 * state, and a struct assignment may become a call to memcpy (unoptimized
 * builds, or copies above a compiler's inline limit), which ASan intercepts and
 * checks. Copy whole words through volatile accesses instead, as the checkpoint
 * restore does for the protected tag storage. */
static void copy_words(void *dst, const void *src, size_t size) {
    typedef uint64_t word_t __attribute__((may_alias));
    volatile word_t *to = dst;
    const volatile word_t *from = src;
    for (size_t i = 0; i < size / sizeof(word_t); i++)
        to[i] = from[i];
}

static void copy_signal_action(struct sigaction *dst, const struct sigaction *src) {
    _Static_assert(sizeof(struct sigaction) % 8 == 0 && _Alignof(struct sigaction) % 8 == 0, "sigaction words");
    copy_words(dst, src, sizeof(*dst));
}

static struct saved_signal_action *saved_action_for_signal(int sig) {
    return sig > 0 && sig < NSIG ? &saved_signal_actions[sig] : NULL;
}

#define SIGNAL_BIT(sig) (UINT64_C(1) << ((sig) - 1))

/* The signals of faults, which end a wrong path. The kernel always has the
 * runtime's handler for them, also when the program asks for SIG_DFL or
 * SIG_IGN, and never blocks them, also when the program does; outside a wrong
 * path, signal_handler gives them that effect. */
static const uint64_t fault_signals = SIGNAL_BIT(SIGSEGV) | SIGNAL_BIT(SIGILL) |
#ifdef TEAPOT_EXPERIMENTAL_AARCH64_BTI
    SIGNAL_BIT(SIGTRAP) |
#endif
    SIGNAL_BIT(SIGFPE) | SIGNAL_BIT(SIGBUS);

static bool is_fault_signal(int sig) {
    return saved_action_for_signal(sig) && (fault_signals & SIGNAL_BIT(sig));
}

/* The fault signals that the program's mask blocks, and those that only the
 * handler that runs now adds to it. */
static uint64_t blocked_by_program LIBCHECKPOINT_PROTECTED_SECTION;
static uint64_t blocked_by_handler LIBCHECKPOINT_PROTECTED_SECTION;
/* Fault signals that somebody sent while the program blocked them. */
static uint64_t held_signals LIBCHECKPOINT_PROTECTED_SECTION;
static siginfo_t held_signal_info[SIGSEGV + 1] LIBCHECKPOINT_PROTECTED_SECTION;
LIBCHECKPOINT_ASSERT_PROTECTED(blocked_by_program);
LIBCHECKPOINT_ASSERT_PROTECTED(blocked_by_handler);
LIBCHECKPOINT_ASSERT_PROTECTED(held_signals);
LIBCHECKPOINT_ASSERT_PROTECTED(held_signal_info);

/* Written once at setup and never read during simulation, so it may stay
 * outside the protected section. File scope gives it the same symbol name with
 * every compiler, for the protected-globals test. */
static stack_t signal_stack;

/* Not for use during simulation. Handlers run on signal_stack; code elsewhere
 * means that the last one is over, also if it left with siglongjmp. */
static uint64_t blocked_faults(uintptr_t sp) {
    if (sp - (uintptr_t)signal_stack.ss_sp >= signal_stack.ss_size)
        blocked_by_handler = 0;
    return blocked_by_program | blocked_by_handler;
}

static void queue_signal(int sig, siginfo_t *info) {
    int result = syscall(SYS_rt_tgsigqueueinfo, getpid(), syscall(SYS_gettid), sig, info);
    assert(result == 0);
}

/* As in the kernel, only the first of several equal signals waits. */
static void hold_signal(int sig, const siginfo_t *info) {
    _Static_assert(sizeof(siginfo_t) % 8 == 0 && _Alignof(siginfo_t) % 8 == 0, "siginfo words");
    if (held_signals & SIGNAL_BIT(sig))
        return;
    copy_words(&held_signal_info[sig], info, sizeof(*info));
    held_signals |= SIGNAL_BIT(sig);
}

/* Called while the kernel blocks all signals: the ones queued here arrive when
 * the caller gives the kernel the next mask. */
static void release_held_signals(void) {
    for (int sig = 1; sig <= SIGSEGV; ++sig) {
        if (!(held_signals & ~(blocked_by_program | blocked_by_handler) & SIGNAL_BIT(sig)))
            continue;
        siginfo_t info;
        copy_words(&info, &held_signal_info[sig], sizeof(info));
        held_signals &= ~SIGNAL_BIT(sig);
        queue_signal(sig, &info);
    }
}

static bool signal_can_refault(int sig, const siginfo_t *info) {
    if (!is_fault_signal(sig) || !info || info->si_code <= 0)
        return false;
    /* These positive-code reports are asynchronous: returning need not
     * execute the instruction that caused them again. */
#ifdef SEGV_MTEAERR
    if (sig == SIGSEGV && info->si_code == SEGV_MTEAERR)
        return false;
#endif
#ifdef BUS_MCEERR_AO
    if (sig == SIGBUS && info->si_code == BUS_MCEERR_AO)
        return false;
#endif
    return true;
}

/* Rewritten code outside the busy runtime keeps live values in these global
 * slots across instruction boundaries, and a rewritten handler's own patches
 * reuse them: checkpoint-site arguments, x64's no-scratch rax at offset 0,
 * every ISA's wrapper spills and RV64's landing-pad slots from the first spill
 * offset through x64's REP DIFT state, and the text-DIFT register saves. The
 * resume target is saved too: an x64 resume stub interrupted at its final jump
 * still reads it, and a handler that rolls back may set its own. */
static const struct { size_t offset, size; } forwarded_scratch_slots[] = {
    {0, 64},
    {SCRATCHPAD_FIRST_SPILL_OFFSET,
     X64_REP_STATE_OFFSET + X64_REP_STATE_SIZE - SCRATCHPAD_FIRST_SPILL_OFFSET},
    {TEXT_DIFT_LLVM_SCRATCH_SAVE_OFFSET, 4096},
};
#define FORWARDED_SLOT_WORDS ((CHECKPOINT_TARGET_METADATA_SIZE + 64 + \
    X64_REP_STATE_OFFSET + X64_REP_STATE_SIZE - SCRATCHPAD_FIRST_SPILL_OFFSET + 4096 + 8) / 8)

/* Volatile word accesses, as for the register tags below: no libc copies. */
static void exchange_forwarded_slots(uint64_t *saved, bool restore) {
    typedef uint64_t slot_word_t __attribute__((may_alias));
    volatile slot_word_t *word = (volatile slot_word_t *)checkpoint_target_metadata;
    for (size_t i = 0; i < CHECKPOINT_TARGET_METADATA_SIZE / 8; ++i, ++saved)
        if (restore) word[i] = *saved; else *saved = word[i];
    for (size_t r = 0; r < sizeof(forwarded_scratch_slots) / sizeof(forwarded_scratch_slots[0]); ++r) {
        word = (volatile slot_word_t *)(scratchpad + forwarded_scratch_slots[r].offset);
        for (size_t i = 0; i < forwarded_scratch_slots[r].size / 8; ++i, ++saved)
            if (restore) word[i] = *saved; else *saved = word[i];
    }
    volatile uintptr_t *target = &teapot_signal_resume_target;
    if (restore) *target = *saved; else *saved = *target;
}

static uintptr_t signal_stack_pointer(void *context) {
    ucontext_t *uc = context;
#if defined(__x86_64__)
    return uc->uc_mcontext.gregs[REG_RSP];
#elif defined(__aarch64__)
    return uc->uc_mcontext.sp;
#else
    return uc->uc_mcontext.__gregs[2];
#endif
}

static void invoke_saved_signal_action(int sig, siginfo_t *info, void *ucontext) {
    struct saved_signal_action *saved = saved_action_for_signal(sig);
    const struct sigaction default_action = { .sa_handler = SIG_DFL };
    // A handler may replace itself. Snapshot its disposition before calling it.
    struct sigaction snapshot;
    const bool blocked = blocked_faults(signal_stack_pointer(ucontext)) & SIGNAL_BIT(sig);
    copy_signal_action(&snapshot, saved && saved->valid && !blocked ? &saved->action : &default_action);
    const struct sigaction *action = &snapshot;
    /* An ignored or blocked signal gets here only as a fault of the program,
     * for which the kernel takes the default action, too. */
    if (action->sa_handler == SIG_DFL || action->sa_handler == SIG_IGN) {
        sigaction(sig, &default_action, NULL);
        // A precise hardware fault repeats at the original instruction after
        // sigreturn, preserving its code and address for the core/tracer.
        // Re-raise only signals that would not naturally occur again.
        if (!signal_can_refault(sig, info))
            raise(sig);
    } else {
        if ((action->sa_flags & SA_RESETHAND) && saved)
            copy_signal_action(&saved->action, &default_action);
        // Teapot blocks all signals while editing the fault context, but an
        // application handler must observe its own mask and NODEFER contract.
        sigset_t mask = ((ucontext_t *)ucontext)->uc_sigmask, previous;
        mask.__val[0] |= action->sa_mask.__val[0];
        if (!(action->sa_flags & SA_NODEFER))
            mask.__val[0] |= SIGNAL_BIT(sig);
        const uint64_t outer_program = blocked_by_program, outer_handler = blocked_by_handler;
        blocked_by_handler |= mask.__val[0] & fault_signals;
        mask.__val[0] &= ~fault_signals;
#ifndef DISABLE_DIFT_RUNTIME
        /* sigreturn restores the interrupted registers, but not their shadow.
         * Keep a per-handler snapshot while signals are blocked, including a
         * queue that may have been interrupted midway through application.
         * Volatile word accesses avoid ASan-intercepted copies of protected
         * storage, as in restore_checkpoint_after_memlog. */
        typedef uint64_t tag_word_t __attribute__((may_alias));
        _Static_assert(DIFT_REG_TAGS_SIZE % sizeof(tag_word_t) == 0, "whole tag words");
        _Static_assert(sizeof(dift_reg_queue_pending) == sizeof(tag_word_t), "whole pending word");
        tag_word_t saved_tags[DIFT_REG_TAGS_SIZE / sizeof(tag_word_t)];
        tag_word_t saved_queued[DIFT_REG_TAGS_SIZE / sizeof(tag_word_t)];
        volatile tag_word_t *tags = (volatile tag_word_t *)dift_reg_tags;
        volatile tag_word_t *queued = (volatile tag_word_t *)dift_reg_queued_tags;
        volatile tag_word_t *pending = (volatile tag_word_t *)dift_reg_queue_pending;
        for (size_t i = 0; i < DIFT_REG_TAGS_SIZE / sizeof(tag_word_t); ++i) {
            saved_tags[i] = tags[i];
            saved_queued[i] = queued[i];
            queued[i] = 0;
        }
        tag_word_t saved_pending = *pending;
        /* The handler must not consume the interrupted instruction's queue. */
        *pending = 0;
#endif
        uint64_t saved_slots[FORWARDED_SLOT_WORDS];
        exchange_forwarded_slots(saved_slots, false);
        sigprocmask(SIG_SETMASK, &mask, &previous);
        if (action->sa_flags & SA_SIGINFO)
            action->sa_sigaction(sig, info, ucontext);
        else
            action->sa_handler(sig);
        sigprocmask(SIG_SETMASK, &previous, NULL);
        exchange_forwarded_slots(saved_slots, true);
#ifndef DISABLE_DIFT_RUNTIME
        for (size_t i = 0; i < DIFT_REG_TAGS_SIZE / sizeof(tag_word_t); ++i) {
            tags[i] = saved_tags[i];
            queued[i] = saved_queued[i];
        }
        *pending = saved_pending;
#endif
        blocked_by_program = outer_program;
        blocked_by_handler = outer_handler;
        release_held_signals();
    }
}

static uintptr_t *signal_program_counter(void *ucontext) {
    ucontext_t *uc = (ucontext_t *)ucontext;
#if defined(__x86_64__)
    return (uintptr_t *)&uc->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    return (uintptr_t *)&uc->uc_mcontext.pc;
#elif defined(__riscv) && __riscv_xlen == 64
#ifndef REG_PC
#define REG_PC 0
#endif
    return (uintptr_t *)&uc->uc_mcontext.__gregs[REG_PC];
#else
#error "Unsupported libcheckpoint signal architecture"
#endif
}

/* Linux's kernel sigset has 64 bits on each supported ISA. Only bits added to
 * the interrupted mask belong here; application-blocked signals stay blocked. */
_Static_assert(NSIG == 65, "Linux kernel signal mask");
uint64_t teapot_pending_signals LIBCHECKPOINT_PROTECTED_SECTION;
uintptr_t teapot_signal_resume_target LIBCHECKPOINT_PROTECTED_SECTION;
LIBCHECKPOINT_ASSERT_PROTECTED(teapot_pending_signals);
LIBCHECKPOINT_ASSERT_PROTECTED(teapot_signal_resume_target);
extern char __start_teapot_checkpoint[], __stop_teapot_checkpoint[];
extern char __start_teapot_restore[], __stop_teapot_restore[];
extern char teapot_restore_registers_end[], teapot_checkpoint_skip_jump[];
extern char teapot_signal_resume_mask_load[], teapot_signal_resume_mask_ready[];
extern char teapot_signal_resume_unblocked[];
extern void teapot_signal_resume(void);

static bool pc_in(uintptr_t pc, const void *start, const void *end) {
    return pc >= (uintptr_t)start && pc < (uintptr_t)end;
}

bool teapot_signal_runtime_busy(void *context) {
    uintptr_t pc = *signal_program_counter(context);
    uintptr_t sp = signal_stack_pointer(context);
    return checkpoint_cnt != 0 || in_restore_memlog ||
        pc_in(pc, __start_teapot_checkpoint, __stop_teapot_checkpoint) ||
        pc_in(pc, __start_teapot_restore, __stop_teapot_restore) ||
        pc_in(pc, teapot_signal_resume, teapot_signal_resume_unblocked) ||
        /* Restore callbacks (coverage, fault publishing) also borrow this
         * stack, even when their PC is outside the runtime's own section. */
        (sp >= (uintptr_t)scratchpad && sp < (uintptr_t)scratchpad + SCRATCHPAD_SIZE);
}

LIBCHECKPOINT_RESTORE_PATH void teapot_signal_prepare_resume(uint64_t *target) {
    if (*target != (uintptr_t)teapot_signal_resume) {
        teapot_signal_resume_target = *target;
        *target = (uintptr_t)teapot_signal_resume;
    }
}

static void defer_signal(int sig, siginfo_t *info, void *context) {
    int interrupted_errno = errno;
    ucontext_t *uc = context;
    uintptr_t *pc = signal_program_counter(context);
    uint64_t bit = SIGNAL_BIT(sig);
    if (sigismember(&uc->uc_sigmask, sig) != 1) {
        sigaddset(&uc->uc_sigmask, sig);
        if (pc_in(*pc, teapot_signal_resume_mask_ready, teapot_signal_resume_unblocked)) {
            /* The stub has transferred ownership to its private stack frame.
             * A second signal before the syscall must join that exact mask. */
            *(uint64_t *)signal_stack_pointer(context) |= bit;
        } else {
            teapot_pending_signals |= bit;
            if (pc_in(*pc, teapot_signal_resume_mask_load, teapot_signal_resume_mask_ready))
                *pc = (uintptr_t)teapot_signal_resume_mask_load;
        }
    }
    queue_signal(sig, info);

    if (checkpoint_cnt == 0) {
        if (pc_in(*pc, __start_teapot_checkpoint, __stop_teapot_checkpoint)) {
            /* An entry may skip speculation altogether. Its ordinary return
             * still has to release the signal; a selected entry saves this
             * same return target in checkpoint_metadata[0]. */
            teapot_signal_prepare_resume(&checkpoint_target_metadata[CHECKPOINT_TARGET_RETURN_ADDR / 8]);
#if defined(__aarch64__)
            if (*pc == (uintptr_t)teapot_checkpoint_skip_jump)
                uc->uc_mcontext.regs[16] = (uintptr_t)teapot_signal_resume;
#elif defined(__riscv)
            if (*pc == (uintptr_t)teapot_checkpoint_skip_jump)
                uc->uc_mcontext.__gregs[5] = (uintptr_t)teapot_signal_resume;
#endif
        } else if (pc_in(*pc, __start_teapot_restore, __stop_teapot_restore)) {
            teapot_signal_prepare_resume(&checkpoint_metadata[0].return_address);
            /* A signal can land after C's pending check, or after assembly
             * loaded the continuation. Replay only the register loads; they
             * use the still-intact checkpoint and need no stack frame. */
            if (pc_in(*pc, restore_checkpoint_registers, teapot_restore_registers_end))
                *pc = (uintptr_t)restore_checkpoint_registers;
        }
    }
    errno = interrupted_errno;
}

static void restart_restore_checkpoint_memlog(void *ucontext) {
    ucontext_t *uc = (ucontext_t *)ucontext;
    uintptr_t stack_top = (uintptr_t)scratchpad + SCRATCHPAD_SIZE;
    uintptr_t continuation = (uintptr_t)&restore_checkpoint_after_memlog;

#if defined(__x86_64__)
    // restore_checkpoint_memlog returns into an ordinary C continuation.
    // Leave RSP at 8 mod 16 after that RET, not at the aligned stack top.
    uintptr_t sp = stack_top - 2 * sizeof(uintptr_t);
    *(uintptr_t *)sp = continuation;
    uc->uc_mcontext.gregs[REG_RSP] = (greg_t)sp;
#elif defined(__aarch64__)
    uc->uc_mcontext.sp = stack_top;
    uc->uc_mcontext.regs[30] = continuation;
#elif defined(__riscv) && __riscv_xlen == 64
    uc->uc_mcontext.__gregs[1] = continuation;
    uc->uc_mcontext.__gregs[2] = stack_top;
#else
#error "Unsupported libcheckpoint signal architecture"
#endif
    *signal_program_counter(ucontext) = (uintptr_t)&restore_checkpoint_memlog;
}

void signal_handler(int sig, siginfo_t *info, void *ucontext) {
#if defined(__riscv) && __riscv_xlen == 64
    /* RV64 spills and landing pads point tp into the scratchpad for a few
     * instructions. This handler, the program's and libc need the thread's
     * own tp for errno and TLS; sigreturn restores the interrupted one. */
    uintptr_t thread_pointer;
    asm volatile("mv %0, tp" : "=r"(thread_pointer));
    if (thread_pointer - (uintptr_t)scratchpad < SCRATCHPAD_SIZE)
        asm volatile("mv tp, %0" :: "r"(*(volatile uint64_t *)(scratchpad + RISCV64_ORIGINAL_TP_OFFSET))
                     : "memory");
#endif
    uintptr_t *pc = signal_program_counter(ucontext);
    /* A signal number alone does not identify a speculative fault. kill(),
     * raise() and sigqueue() deliver application notifications with nonpositive
     * codes, even when they interrupt a checkpoint or memory-log replay. */
    const bool kernel_fault = signal_can_refault(sig, info);
    struct saved_signal_action *saved = saved_action_for_signal(sig);
    bool has_handler = saved && saved->valid && saved->action.sa_handler != SIG_DFL &&
                       saved->action.sa_handler != SIG_IGN;
    if (!kernel_fault) {
        const bool busy = teapot_signal_runtime_busy(ucontext);
        const uint64_t blocked = busy ? blocked_by_program : blocked_faults(signal_stack_pointer(ucontext));
        if (blocked & SIGNAL_BIT(sig)) {
            hold_signal(sig, info);
            return;
        }
        if (busy && has_handler) {
            defer_signal(sig, info, ucontext);
            return;
        }
        if (saved && saved->valid && saved->action.sa_handler == SIG_IGN)
            return;
    }

#ifdef TEAPOT_RISCV_LP64_PURE
    /* A real illegal instruction on a wrong path means that code for a CPU
     * with floating point got into the program. Stop before the memory log is
     * replayed or the path rolled back, which would hide it. Only
     * async-signal-safe calls here. */
    if (sig == SIGILL && kernel_fault && (checkpoint_cnt != 0 || in_restore_memlog != 0)) {
        static const char message[] = LIBCHECKPOINT_RISCV_PURE_SIGILL_DIAGNOSTIC;
        (void)write(STDERR_FILENO, message, sizeof(message) - 1);
        _exit(LIBCHECKPOINT_RISCV_PURE_SIGILL_EXIT_STATUS);
    }
#endif

#if defined(ENABLE_FAULT_TRAINING) && FAULT_RISC_NATIVE
    /* Synchronous v4 copies are transient-only. Do not inspect, print or
     * forward their changed bootstrap register, including impossible depth
     * zero/replay contexts. Asynchronous reports (including positive-code MTE
     * or machine-check notifications) and BTI/PAC/non-memory exceptions keep
     * their baseline routing below. */
    if ((sig == SIGSEGV || sig == SIGBUS) && signal_can_refault(sig, info) &&
            teapot_fault_risc_copied_kernel(*pc, checkpoint_cnt != 0, in_restore_memlog != 0)) {
        teapot_fault_train(sig, info, *pc, true, false);
        *pc = (uintptr_t)&restore_checkpoint_SIGSEGV;
        return;
    }
#endif

    if (kernel_fault && in_restore_memlog) {
        restart_restore_checkpoint_memlog(ucontext);
#ifdef TEAPOT_EXPERIMENTAL_AARCH64_BTI
    } else if (kernel_fault && teapot_aarch64_pac_signal &&
               teapot_aarch64_pac_signal(sig, info, ucontext)) {
        return;
    } else if (kernel_fault && teapot_aarch64_bti_signal &&
               teapot_aarch64_bti_signal(sig, info, ucontext)) {
        return;
#endif
    } else if (kernel_fault && checkpoint_cnt != 0) {
        /* A table site continues: a faulting transient load completes with 0,
         * a faulting transient store is dropped. Every other PC, cause and
         * non-memory trap keeps the rollback below. */
        if (teapot_fc_try(sig, info, ucontext))
            return;
        /* Metadata/training only: fault classification and rollback are
         * unchanged. PAC/BTI handlers above have first refusal. */
#ifdef ENABLE_FAULT_TRAINING
        teapot_fault_train(sig, info, *pc, true, false);
#endif
        *pc = (uintptr_t)&restore_checkpoint_SIGSEGV;
    } else {
        /* Keep the diagnostic for the original fault signal numbers, including
         * kill/raise notifications. Other application signals forward silently.
         * The interrupted code may hold stdio/locale locks; preserve errno. */
        static const char message[] = "Teapot: forwarding application signal\n";
        int interrupted_errno = errno;
        if (is_fault_signal(sig))
            (void)write(STDERR_FILENO, message, sizeof(message) - 1);
        errno = interrupted_errno;
        if (has_handler)
            assert(!teapot_signal_runtime_busy(ucontext));
        invoke_saved_signal_action(sig, info, ucontext);
    }
}

/* The flags of the program that the kernel applies, not the runtime. An
 * ignored signal must not end a system call. */
static int kernel_action_flags(const struct sigaction *program) {
    return (program->sa_flags & (SA_RESTART | SA_NOCLDSTOP | SA_NOCLDWAIT)) |
           (program->sa_handler == SIG_IGN ? SA_RESTART : 0);
}

static void install_signal_handler(int sig, const struct sigaction *action) {
    struct saved_signal_action *saved = saved_action_for_signal(sig);
    struct sigaction previous;
    if (sigaction(sig, NULL, &previous) != 0) {
        perror("sigaction");
        abort();
    }
    // Re-enabling the runtime must not chain its handler back to itself.
    if (!((previous.sa_flags & SA_SIGINFO) && previous.sa_sigaction == signal_handler)) {
        copy_signal_action(&saved->action, &previous);
        saved->valid = true;
    }
    struct sigaction runtime_action = *action;
    runtime_action.sa_flags |= kernel_action_flags(&saved->action);
    if (sigaction(sig, &runtime_action, NULL) != 0) {
        perror("sigaction");
        abort();
    }
}

int sigaction__teapot_wrapper__(int sig, const struct sigaction *action,
                                struct sigaction *old_action) {
    struct saved_signal_action *saved = saved_action_for_signal(sig);
    if (!saved)
        return sigaction(sig, action, old_action);

    // Only rewritten calls use this entry; runtime/libc/ASan still call libc.
    sigset_t all, previous_mask;
    sigfillset(&all);
    if (sigprocmask(SIG_BLOCK, &all, &previous_mask) != 0)
        return -1;
    struct sigaction previous_action;
    int result = sigaction(sig, NULL, &previous_action);
    if (result == 0 && (previous_action.sa_flags & SA_SIGINFO) &&
            previous_action.sa_sigaction == signal_handler && saved->valid)
        copy_signal_action(&previous_action, &saved->action);
    if (result == 0 && action) {
        const struct sigaction next_action = *action;
        struct sigaction runtime_action = {
            .sa_sigaction = signal_handler,
            .sa_flags = SA_ONSTACK | SA_SIGINFO | kernel_action_flags(&next_action)
        };
        sigfillset(&runtime_action.sa_mask);
        const bool kernel_does_it = !is_fault_signal(sig) &&
            (next_action.sa_handler == SIG_DFL || next_action.sa_handler == SIG_IGN);
        result = sigaction(sig, kernel_does_it ? &next_action : &runtime_action, NULL);
        if (result == 0) {
            copy_signal_action(&saved->action, &next_action);
            saved->valid = true;
        }
    }
    if (result == 0 && old_action)
        *old_action = previous_action;
    const int saved_errno = errno;
    sigprocmask(SIG_SETMASK, &previous_mask, NULL);
    errno = saved_errno;
    return result;
}

int sigprocmask__teapot_wrapper__(int how, const sigset_t *set, sigset_t *old_set) {
    const uint64_t change = set ? set->__val[0] : 0;
    if (set && how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK) {
        errno = EINVAL;
        return -1;
    }
    sigset_t all, mask;
    sigfillset(&all);
    if (sigprocmask(SIG_BLOCK, &all, &mask) != 0)
        return -1;
    /* The program's mask: the kernel's and the fault signals. */
    uint64_t blocked = mask.__val[0] | blocked_faults((uintptr_t)__builtin_frame_address(0));
    if (old_set)
        old_set->__val[0] = blocked;
    if (set) {
        blocked = how == SIG_SETMASK ? change : how == SIG_BLOCK ? blocked | change : blocked & ~change;
        blocked_by_handler &= blocked;
    }
    blocked_by_program = blocked & fault_signals & ~blocked_by_handler;
    release_held_signals();
    mask.__val[0] = blocked & ~fault_signals;
    return sigprocmask(SIG_SETMASK, &mask, NULL);
}

int pthread_sigmask__teapot_wrapper__(int how, const sigset_t *set, sigset_t *old_set) {
    const int saved_errno = errno;
    const int result = sigprocmask__teapot_wrapper__(how, set, old_set) == 0 ? 0 : errno;
    errno = saved_errno;
    return result;
}

teapot_signal_function signal__teapot_wrapper__(int sig, teapot_signal_function handler) {
    if (handler == SIG_ERR) {
        errno = EINVAL;
        return SIG_ERR;
    }
    // Linux/glibc's default signal() interface uses BSD semantics.
    struct sigaction action = { .sa_handler = handler, .sa_flags = SA_RESTART }, previous;
    sigemptyset(&action.sa_mask);
    sigaddset(&action.sa_mask, sig);
    if (sigaction__teapot_wrapper__(sig, &action, &previous) != 0)
        return SIG_ERR;
    return previous.sa_handler;
}

/* glibc hides this obsolete alias declaration with _GNU_SOURCE/XOPEN2K8,
 * although its exported entry point remains available for existing programs. */
extern teapot_signal_function bsd_signal(int, teapot_signal_function);

static teapot_signal_function install_sysv_signal(int sig, teapot_signal_function handler) {
    if (handler == SIG_ERR || sig < 1 || sig >= NSIG) {
        errno = EINVAL;
        return SIG_ERR;
    }
    struct sigaction action = {
        .sa_handler = handler, .sa_flags = SA_RESETHAND | SA_NODEFER
    }, previous;
#ifdef SA_INTERRUPT
    /* Obsolete on Linux, but present in glibc's recorded SysV action. */
    action.sa_flags |= SA_INTERRUPT;
#endif
    sigemptyset(&action.sa_mask);
    if (sigaction__teapot_wrapper__(sig, &action, &previous) != 0)
        return SIG_ERR;
    return previous.sa_handler;
}

teapot_signal_function __sysv_signal__teapot_wrapper__(int sig, teapot_signal_function handler) {
    return install_sysv_signal(sig, handler);
}

teapot_signal_function sysv_signal__teapot_wrapper__(int sig, teapot_signal_function handler) {
    return install_sysv_signal(sig, handler);
}

teapot_signal_function bsd_signal__teapot_wrapper__(int sig, teapot_signal_function handler) {
    return signal__teapot_wrapper__(sig, handler);
}

teapot_signal_function ssignal__teapot_wrapper__(int sig, teapot_signal_function handler) {
    return signal__teapot_wrapper__(sig, handler);
}

teapot_signal_function sigset__teapot_wrapper__(int sig, teapot_signal_function handler) {

    sigset_t set, previous_mask;
    struct sigaction previous;
    sigemptyset(&set);
    if (sigaddset(&set, sig) != 0)
        return SIG_ERR;
    if (handler == SIG_HOLD) {
        if (sigprocmask__teapot_wrapper__(SIG_BLOCK, &set, &previous_mask) != 0)
            return SIG_ERR;
        if (sigismember(&previous_mask, sig) == 1)
            return SIG_HOLD;
        if (sigaction__teapot_wrapper__(sig, NULL, &previous) != 0)
            return SIG_ERR;
        return previous.sa_handler;
    }

    /* sigset is persistent, with an empty sa_mask and no action flags. It is
     * not glibc's one-shot __sysv_signal interface. Install before unblocking,
     * and return SIG_HOLD when the previous thread mask held this signal. */
    struct sigaction action = { .sa_handler = handler, .sa_flags = 0 };
    sigemptyset(&action.sa_mask);
    if (sigaction__teapot_wrapper__(sig, &action, &previous) != 0)
        return SIG_ERR;
    if (sigprocmask__teapot_wrapper__(SIG_UNBLOCK, &set, &previous_mask) != 0)
        return SIG_ERR;
    return sigismember(&previous_mask, sig) == 1 ? SIG_HOLD : previous.sa_handler;
}

void setup_signal_handler() {
    // The kernel's frame (including extended CPU state) and the handler's
    // stack are separate budgets. SIGSTKSZ alone can leave too little room
    // for forwarding an application's handler on older libc/newer CPUs.
    // Keep this independent of application/scratch stacks and guard both ends.
    stack_t *const ss = &signal_stack;
    if (ss->ss_sp == NULL) {
        const size_t handler_budget = 64 * 1024 + FORWARDED_SLOT_WORDS * 8;
        size_t frame_size = getauxval(AT_MINSIGSTKSZ);
        if (frame_size < (size_t)SIGSTKSZ)
            frame_size = (size_t)SIGSTKSZ;
        long page_size = sysconf(_SC_PAGESIZE);
        if (page_size <= 0 ||
                frame_size > SIZE_MAX - handler_budget - 3 * (size_t)page_size)
            abort();
        size_t size = ((frame_size + handler_budget + page_size - 1) /
                       page_size) * page_size;
        /* Every handler runs here. On AArch64 its rewritten code also spills
         * to sp - AARCH64_SHADOW_STACK_SIZE, so reserve that window with it. */
#if defined(__aarch64__)
        const size_t window = AARCH64_SHADOW_STACK_SIZE;
#else
        const size_t window = 0;
#endif
        const size_t span = window + size + 2 * page_size;
        char *mapping = mmap(NULL, span, PROT_NONE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (mapping == MAP_FAILED) {
            perror("mmap signal stack");
            abort();
        }
        char *stack = mapping + page_size + window;
        if (mprotect(stack, size, PROT_READ | PROT_WRITE) != 0 ||
                (window && mprotect(stack - window, size, PROT_READ | PROT_WRITE) != 0)) {
            perror("mprotect signal stack");
            munmap(mapping, span);
            abort();
        }
        ss->ss_sp = stack;
        ss->ss_size = size;
    }
    struct sigaction sa = {
        .sa_sigaction = signal_handler,
        .sa_flags = SA_ONSTACK | SA_SIGINFO
    };
    if (sigaltstack(ss, NULL) != 0) {
        perror("sigaltstack");
        abort();
    }
    sigfillset(&sa.sa_mask);
    install_signal_handler(SIGSEGV, &sa);
    install_signal_handler(SIGILL, &sa);
    install_signal_handler(SIGFPE, &sa);
    install_signal_handler(SIGBUS, &sa);
#ifdef TEAPOT_EXPERIMENTAL_AARCH64_BTI
    install_signal_handler(SIGTRAP, &sa);
#endif
    /* The mask that the program was started with may block them. */
    sigset_t none;
    sigemptyset(&none);
    sigprocmask__teapot_wrapper__(SIG_BLOCK, &none, NULL);
}

/* The application's own alternate stack, as sigaltstack reports it back.
 * Handlers keep running on signal_stack: it has room for forwarding and, on
 * AArch64, the spill window below it that rewritten handler code uses. */
static stack_t application_signal_stack LIBCHECKPOINT_PROTECTED_SECTION = { .ss_flags = SS_DISABLE };
LIBCHECKPOINT_ASSERT_PROTECTED(application_signal_stack);

int sigaltstack__teapot_wrapper__(const stack_t *stack, stack_t *old_stack) {
    sigset_t all, previous_mask;
    sigfillset(&all);
    if (sigprocmask(SIG_BLOCK, &all, &previous_mask) != 0)
        return -1;
    /* Let the kernel validate the request (EINVAL, ENOMEM, or EPERM while a
     * handler runs on the alternate stack), then put the runtime's back. With
     * every signal blocked, nothing runs on the application's in between. */
    stack_t requested = {0}, kernel_old;
    if (stack)
        requested = *stack;
    int result = sigaltstack(stack ? &requested : NULL, &kernel_old);
    if (result == 0 && stack && signal_stack.ss_sp && sigaltstack(&signal_stack, NULL) != 0)
        abort();
    if (result == 0 && old_stack) {
        /* Field by field: the record is poisoned like other protected state. */
        old_stack->ss_sp = application_signal_stack.ss_sp;
        old_stack->ss_size = application_signal_stack.ss_size;
        old_stack->ss_flags = application_signal_stack.ss_flags;
        // A handler runs on the runtime's stack in place of the application's.
        if (!(old_stack->ss_flags & SS_DISABLE) && (kernel_old.ss_flags & SS_ONSTACK))
            old_stack->ss_flags |= SS_ONSTACK;
    }
    if (result == 0 && stack) {
        const bool disable = (requested.ss_flags & ~SS_AUTODISARM) == SS_DISABLE;
        application_signal_stack.ss_sp = disable ? NULL : requested.ss_sp;
        application_signal_stack.ss_size = disable ? 0 : requested.ss_size;
        application_signal_stack.ss_flags = (disable ? SS_DISABLE : 0) | (requested.ss_flags & SS_AUTODISARM);
    }
    const int saved_errno = errno;
    sigprocmask(SIG_SETMASK, &previous_mask, NULL);
    errno = saved_errno;
    return result;
}
