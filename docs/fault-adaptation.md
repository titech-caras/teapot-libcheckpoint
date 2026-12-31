# Faults on wrong paths

Normally, a fault on a wrong path costs a signal and ends the path. There are two ways to do better; a program has one or the other. Both leave faults outside wrong paths alone.

## Going on after a fault

This is what Teapot does, unless it is called with `--no-fault-continue` or `--adaptive-fault-precheck`. It writes a table of the loads and stores on wrong paths into the program. When one of them faults, the runtime looks it up and lets the path go on:

- A load gives 0. The label of the result comes from the address, as for a load that works, without a label from memory.
- On x86-64, an instruction that calculates with the memory operand, sets the flags or loads only a part of a vector register (`cmp $5, (%rax)`, `add (%rax), %rdx`, `movhps (%rax), %xmm0`) is completed as if memory held 0, with its result and flags. The CPU does this itself: at the first fault of the instruction, the runtime makes a copy of it that reads 64 bytes of zeros and jumps back behind the original. This needs executable memory; where the system refuses it, the program stops at the start with a message. A division by this 0 ends the path, and so do the few forms that cannot be copied: a gather, and a bit test with its bit number in a register.
- A store is dropped, with its entry in the memory log and its label. An x86-64 instruction that reads, calculates and writes (`decl (%rax)`) still sets the flags, as if memory had held 0.
- An address register that the instruction changes gets its new value.
- An instruction that Teapot itself inserted before the access is completed alone, in the same way.

This holds for unmapped and protected addresses, for bus errors, for addresses that are not canonical on x86-64, and for synchronous tag faults. Every other fault, and every fault at an instruction that is not in the table, ends the path as usual.

`TEAPOT_FC_COUNTS=1` prints one line at the end of the program:

```text
[teapot], FC_COUNTS modules=1 sites=4 loads=40 stores=0 sigsegv=0 gens=0 uncopied=0
```

`sites` are the entries of the table; `loads`, `stores` and `gens` (inserted instructions) count the faults that were passed over, `sigsegv` the paths that ended through a fault all the same, `uncopied` those of them at an instruction that cannot be copied. `include/fault_continue.h` describes the table.

## Checks in front of accesses that often fault

`teapot --adaptive-fault-precheck` with `TEAPOT_ENABLE_FAULT_TRAINING=ON` and `TEAPOT_ENABLE_FAULT_PUBLISHING=ON`. How to use it, and its limits: [docs/adaptive-prechecks.md](https://github.com/titech-caras/teapot/blob/multiarch/docs/adaptive-prechecks.md) in Teapot.

What the runtime does:

1. Before the program starts, it compares the table with the code: addresses, instructions, access rights. A table that does not fit ends the program with `libcheckpoint: invalid fault-site metadata: …`.
2. The signal handler counts the faults of each access in the table: loads, on x86-64 also stores. After the second one it notes the access.
3. When the wrong path has ended and memory is restored, the runtime replaces the access by a jump to its check. For this moment the code is writable and not executable, and all signals are blocked.
4. The check computes the address. If it is sure to fault, the path ends at once, without a signal; otherwise the access runs.

An address is sure to fault

- below `vm.mmap_min_addr`, if the process has no right to map memory there (`CAP_SYS_RAWIO`, `MMAP_PAGE_ZERO`) and nothing is mapped there,
- on x86-64, from 2^56 on, if the CPU does not ignore address bits (LAM),
- on RISC-V, above the end of the address space, if the kernel reports it and pointer masking is off.

If the runtime cannot establish one of these facts, it leaves out that check, or the whole feature; the faults then take the usual way. One program can have up to 256 modules and 1,048,576 such accesses, and a module must stay loaded until the program ends. With `TEAPOT_ENABLE_FAULT_TRAINING` alone, the runtime counts and changes nothing; only the tests use this.
