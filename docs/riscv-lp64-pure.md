# RISC-V without floating point

`-DTEAPOT_RISCV_PROFILE=lp64-pure` builds a runtime for RV64 CPUs without floating-point registers. It goes with `teapot --riscv-profile lp64-pure`; [docs/architectures.md](https://github.com/titech-caras/teapot/blob/multiarch/docs/architectures.md#risc-v-without-floating-point) in Teapot says how to link and check the program.

- The compiler must use the calling convention LP64 and have M, A, C, Zicsr, Zifencei and Zicond switched on, but none of the floating-point, vector and bit-manipulation extensions (F, D, V, Zfh, Zfinx, Zba, Zbb and their relatives). `include/config.h` checks this for every file, also for the zlib wrappers.
- `TEAPOT_ENABLE_RISCV_FLOAT_STATE` must be `OFF`.
- The contract has three more fields: `riscv.calling_abi`, `riscv.profile` and `riscv.fp_policy`. It fits no program that was rewritten for the default profile.

The runtime does not save floating-point registers, so code that uses them would go on with values from the wrong path after a rollback. That LP64 is the calling convention does not prove that no such code is there. Two things guard against it:

- The check of the finished files with `objdump`, which Teapot's page describes. Shared libraries of the system are not part of it. It is needed in QEMU, too: QEMU's user mode lets a program access the register `fcsr` even if F and D are switched off.
- An illegal instruction on a wrong path is not rolled back. The program ends with status 132 and `Teapot: fatal lp64-pure kernel SIGILL during speculation or memlog replay`. An illegal instruction outside a wrong path, and a `SIGILL` that somebody sends, go to the program as usual.
