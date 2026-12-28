# Signals

The runtime needs `SIGSEGV`, `SIGILL`, `SIGFPE` and `SIGBUS` (and `SIGTRAP` with `TEAPOT_EXPERIMENTAL_AARCH64_BTI`): a fault on a wrong path ends the path instead of the program. It installs its handler for them at the start.

## Handlers of the program

Teapot sends the program's calls of `sigaction`, `signal`, `bsd_signal`, `ssignal`, `sysv_signal`, `__sysv_signal`, `sigset` and `sigaltstack` to the runtime. For every signal for which the program sets a handler, the runtime remembers the program's settings, installs its own handler and calls the program's from there:

- A fault outside a wrong path goes to the program's handler with its original information. Without a handler, the program ends with the original fault. For the fault signals, the line `Teapot: forwarding application signal` appears on stderr.
- A signal that arrives from outside while a wrong path runs (`kill`, a timer, a child that ended) is held back until the path has ended.
- The program's signal mask, `SA_NODEFER`, `SA_RESETHAND`, `SA_RESTART`, `SA_NOCLDSTOP` and `SA_NOCLDWAIT` apply. `signal`, `bsd_signal` and `ssignal` restart system calls, as in glibc.
- A question for the current setting returns the program's setting, not the runtime's.

`SIG_DFL` and `SIG_IGN` go directly to the kernel.

## Signal stack

All handlers run on a stack of the runtime. It has room for the kernel's frame and 64 KiB for the handler, with a guard page at both ends. A stack that the program sets with `sigaltstack` is checked and reported back, but not used.

## Limits

- `SIG_DFL` or `SIG_IGN` for one of the runtime's own signals also removes the runtime's handler. The next fault on a wrong path then ends the program.
- `sigaction` calls inside the C library, ASan or a library that is not rewritten do not pass through the runtime and can replace its handler.
- A handler that needs more than 64 KiB of stack is not supported, and neither is `siginterrupt`.
