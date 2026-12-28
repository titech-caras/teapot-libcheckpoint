# Signals

The runtime needs `SIGSEGV`, `SIGILL`, `SIGFPE` and `SIGBUS` (and `SIGTRAP` with `TEAPOT_EXPERIMENTAL_AARCH64_BTI`): a fault on a wrong path ends the path instead of the program. It installs its handler for them at the start.

## Handlers of the program

Teapot sends the program's calls of `sigaction`, `signal`, `bsd_signal`, `ssignal`, `sysv_signal`, `__sysv_signal`, `sigset`, `sigaltstack`, `sigprocmask` and `pthread_sigmask` to the runtime. For every signal for which the program sets a handler, the runtime remembers the program's settings, installs its own handler and calls the program's from there:

- A fault outside a wrong path goes to the program's handler with its original information. Without a handler, the program ends with the original fault. For the fault signals, the line `Teapot: forwarding application signal` appears on stderr.
- A signal that arrives from outside while a wrong path runs (`kill`, a timer, a child that ended) is held back until the path has ended.
- The program's signal mask, `SA_NODEFER`, `SA_RESETHAND`, `SA_RESTART`, `SA_NOCLDSTOP` and `SA_NOCLDWAIT` apply. `signal`, `bsd_signal` and `ssignal` restart system calls, as in glibc.
- A question for the current setting returns the program's setting, not the runtime's.

`SIG_DFL` and `SIG_IGN` go directly to the kernel, except for the runtime's own signals. For these, the runtime's handler stays installed, so that faults on wrong paths still end only the path. Outside wrong paths it does what the kernel would do: with `SIG_DFL`, a fault or a signal that somebody sends ends the program; with `SIG_IGN`, a signal that somebody sends has no effect, and a fault ends the program all the same. This also holds for a setting that the program had when it was started.

## Blocked signals

The kernel never blocks the runtime's own signals, because a fault on a wrong path would then end the program. If the program blocks them with `sigprocmask` or `pthread_sigmask`, or in the `sa_mask` of a handler, the runtime only remembers it. The program reads back the mask that it has set. As with the kernel, a blocked signal that somebody sends waits until the program unblocks it, and a fault outside a wrong path ends the program. All this also holds for a mask that the program had when it was started.

The kernel handles all other signals in the mask.

## Signal stack

All handlers run on a stack of the runtime. It has room for the kernel's frame and 64 KiB for the handler, with a guard page at both ends. A stack that the program sets with `sigaltstack` is checked and reported back, but not used.

## Limits

- If the program ignores one of the runtime's own signals and somebody sends it, system calls that the kernel never restarts, such as `poll` and `nanosleep`, return early.
- If the program ignores or blocks one of these signals and then replaces itself with `exec`, the new program starts with `SIG_DFL` and with the signal unblocked.
- `sigpending`, `sigwait`, `signalfd` and the masks of `sigsuspend`, `pselect` and `ppoll` do not know of a blocked signal that the runtime keeps. The old calls `sighold`, `sigblock` and `sigsetmask` still block in the kernel.
- If a handler leaves with `longjmp` instead of `siglongjmp`, the runtime's own signals that only this handler had blocked are unblocked again. The kernel would keep them blocked.
- If the program has a handler for one of these signals, somebody sends the signal while a wrong path runs, and the path then faults with the same signal, the kernel ends the program.
- `sigaction` calls inside the C library, ASan or a library that is not rewritten do not pass through the runtime and can replace its handler.
- A handler that needs more than 64 KiB of stack is not supported, and neither is `siginterrupt`.
