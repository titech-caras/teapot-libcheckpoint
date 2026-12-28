# libcheckpoint

This is the runtime library of [Teapot](https://github.com/titech-caras/teapot). Teapot rewrites a compiled program so that it runs the wrong side of its branches, too, as a CPU does when it predicts a branch wrongly, and reports the accesses that could leak a secret there. The rewritten program is linked with this library, which

- saves the registers when a wrong path starts, and restores registers and memory when it ends,
- catches the faults that happen on wrong paths,
- keeps the labels that show which data comes from the input, and carries them through calls of the C library,
- writes the reports to stderr, or to a fuzzer.

It runs on 64-bit Linux with glibc, on x86-64, AArch64 and RISC-V. You need it only together with Teapot, which has it as a submodule: start with [Teapot's README](https://github.com/titech-caras/teapot/blob/multiarch/README.md).

## Build

The commands run in a checkout of this repository, in Teapot the folder `libcheckpoint`. Teapot's container has all the compilers. Elsewhere you need CMake, GCC or Clang with its C++ part, `llvm-objcopy` or the `objcopy` of the toolchain, and Python 3 for the tests (`-DBUILD_TESTING=OFF` does without).

x86-64:

```shell
cmake -S . -B build
cmake --build build --target checkpoint -j4
```

AArch64, with ASan's shadow memory or with memory tags (MTE):

```shell
cmake -S . -B build-arm -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc
cmake --build build-arm --target checkpoint -j4

cmake -S . -B build-mte -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc -DTEAPOT_AARCH64_TAG_STORAGE=mte
cmake --build build-mte --target checkpoint -j4
```

RISC-V, for QEMU and for hardware with 39-bit addresses (Sv39):

```shell
cmake -S . -B build-riscv -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=riscv64 \
    -DCMAKE_C_COMPILER=riscv64-linux-gnu-gcc \
    -DTEAPOT_ENABLE_RISCV_FLOAT_STATE=ON -DTEAPOT_DIFT_LAYOUT=riscv64-sv39
cmake --build build-riscv --target checkpoint -j4
```

Every build folder then has an archive and, beside it, its contract file:

| Target | Files | For |
|---|---|---|
| `checkpoint` | `libcheckpoint.a`, `libcheckpoint.contract.json` | one wrong branch at a time |
| `checkpoint_nested_hashed` | `libcheckpoint_nested_hashed.a`, `libcheckpoint_nested_hashed.contract.json` | nested speculation, up to six deep; needs `TEAPOT_BUILD_NESTED_RUNTIME=ON` |
| `checkpoint_dift_zlib_wrappers` | `libcheckpoint_dift_zlib_wrappers.a` | programs that call zlib's `inflate` functions; needs `TEAPOT_BUILD_DIFT_ZLIB_WRAPPERS=ON` |

The contract file tells Teapot how the archive was built: pass it with `--runtime-contract` when you rewrite the program. A program only links with, and starts on, a runtime of the same contract ([docs/contract.md](docs/contract.md)). `cmake --install build --prefix DIR` copies archives, contract files and headers to `DIR`.

## Options

| CMake option | Default | Purpose |
|---|---|---|
| `TEAPOT_DIFT_LAYOUT` | `x64-la48-asan-new`, `aarch64-vma42`, `riscv64-sv48` | where the labels are in the address space, see [Teapot's list](https://github.com/titech-caras/teapot/blob/multiarch/docs/architectures.md#address-layouts) |
| `TEAPOT_BUILD_NESTED_RUNTIME` | `OFF` | also builds `checkpoint_nested_hashed` |
| `TEAPOT_BUILD_DIFT_ZLIB_WRAPPERS` | `OFF` | also builds `checkpoint_dift_zlib_wrappers`; needs zlib 1.2.6 or newer |
| `TEAPOT_ENABLE_COVERAGE` | `OFF`; `ON` if the compiler is `hfuzz-clang` or `hfuzz-gcc` | wrong paths count as coverage for honggfuzz |
| `TEAPOT_AARCH64_TAG_STORAGE` | `shadow` | `mte` keeps the out-of-bounds marks in the CPU's memory tags instead of ASan's shadow, see [docs/memory-tags.md](docs/memory-tags.md) |
| `TEAPOT_ENABLE_RISCV_FLOAT_STATE` | `OFF` | saves the floating-point registers of RISC-V. Teapot requires `ON`, except for `lp64-pure` |
| `TEAPOT_RISCV_PROFILE` | `default` | `lp64-pure`: a RISC-V runtime without floating point, see [docs/riscv-lp64-pure.md](docs/riscv-lp64-pure.md) |
| `TEAPOT_ENABLE_FAULT_CONTINUE` | `OFF` | for `teapot --fault-continue`: a wrong path goes on after a fault, see [docs/fault-adaptation.md](docs/fault-adaptation.md) |
| `TEAPOT_ENABLE_FAULT_TRAINING`, `TEAPOT_ENABLE_FAULT_PUBLISHING` | `OFF` | both `ON` for `teapot --adaptive-fault-precheck`, see [docs/fault-adaptation.md](docs/fault-adaptation.md) |
| `TEAPOT_ENABLE_TRANSIENT_STORE_GUARD` | `OFF` | for `teapot --transient-store-guard` |
| `TEAPOT_EXPERIMENTAL_AARCH64_BTI` | `OFF` | for `teapot --target-identification=aarch64-bti-pac`; experimental |
| `TEAPOT_SHADOW_MAPPING_ENFORCEMENT` | `ON` | stops a program that changes the runtime's memory, see [docs/mappings.md](docs/mappings.md) |
| `TEAPOT_X64_VECTOR_STATE` | `auto` | `auto` lets the rewriter decide which vector registers are saved; `xmm0-7`, `sse`, `avx` or `full` force one choice |
| `TEAPOT_ENABLE_DIFT_RUNTIME` | `ON` | `OFF` leaves out the memory for labels, for programs rewritten with `--disable-dift --disable-port-gadgets` |
| `TEAPOT_AARCH64_SHADOW_STACK_CONFIG` | `include/aarch64_shadow_stack.h` | another header with the places for saved registers, see [docs/contract.md](docs/contract.md#aarch64-shadow-stack) |
| `CHECKPOINT_ARCH` | from the compiler | `x86_64`, `aarch64` or `riscv64`, if it is not recognized |

The build type is `Release` unless you set another. With `-DCMAKE_C_FLAGS=-DVERBOSE` the program prints at its end how many wrong paths ran, why they ended and how many reports there were.

## Link

[Teapot's README](https://github.com/titech-caras/teapot/blob/multiarch/README.md) and [docs/architectures.md](https://github.com/titech-caras/teapot/blob/multiarch/docs/architectures.md) have complete commands. In short:

- Put the archive behind the rewritten program: `-lcheckpoint` or `-lcheckpoint_nested_hashed`. The zlib wrappers go in front of it, `-lz` behind it.
- Link AddressSanitizer (`-lasan`), except with memory tags. The library uses ASan's shadow memory and has none of its own.
- Use Teapot's linker script for the architecture. It makes the runtime start before ASan calls functions of the program.
- A runtime for fuzzing calls `hfuzz_trace_pc`, `__sanitizer_cov_trace_pc_guard_init` and `__sanitizer_cov_trace_pc_guard`, which honggfuzz defines. Without honggfuzz the program does not link; the commands are in [docs/fuzzing.md](https://github.com/titech-caras/teapot/blob/multiarch/docs/fuzzing.md).

## Environment variables

The program reads them once, at its start.

| Variable | Read by | Meaning |
|---|---|---|
| `TEAPOT_NESTED_SEED` | `checkpoint_nested_hashed` | Hexadecimal seed, up to 64 bits, for the choice of nested wrong paths. Without it, the seed comes from the content of the file named by the first argument; other inputs, such as pipes, all get the same seed. |
| `HF_TEAPOT_REPORT_FD` | all | Number of an open pipe, above 2. Each report is also written there as `TPGADGET 2 TYPE ADDRESS LABEL`. If the pipe was full, `TPDROP 1 COUNT` tells how many were lost. Only the started process writes, not its children. |
| `TEAPOT_FC_COUNTS` | runtimes with `TEAPOT_ENABLE_FAULT_CONTINUE` | `1` prints at the end how many faults were passed over. |
| `TEAPOT_FAULT_ADAPTATION` | runtimes with `TEAPOT_ENABLE_FAULT_TRAINING` | Any value other than `1`, such as `0`, switches the adaptive prechecks off. |

## Limits

- One thread. Programs that start threads are not supported.
- The program must not change the runtime's memory ([docs/mappings.md](docs/mappings.md)) or take over its signals ([docs/signals.md](docs/signals.md)).
- On AArch64 the program can use 8 MiB of stack.

## Tests

Some tests need ASan or `ld.lld` and are left out without them.

```shell
cmake -S . -B build
cmake --build build -j4
ctest --test-dir build -j4
```

For another architecture, name the emulator. The ASan library of Ubuntu's RISC-V cross compiler does not start under QEMU, so `-E poisoned` skips its tests:

```shell
cmake -S . -B build-riscv-test -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=riscv64 \
    -DCMAKE_C_COMPILER=riscv64-linux-gnu-gcc \
    -DTEAPOT_ENABLE_RISCV_FLOAT_STATE=ON -DTEAPOT_DIFT_LAYOUT=riscv64-sv39 \
    "-DCMAKE_CROSSCOMPILING_EMULATOR=qemu-riscv64;-R;0x4000000000;-s;33554432;-L;/usr/riscv64-linux-gnu"
cmake --build build-riscv-test -j4
ctest --test-dir build-riscv-test -j4 -E poisoned
```

## More

| Document | Content |
|---|---|
| [docs/contract.md](docs/contract.md) | what rewriter and runtime agree on, and what to change together |
| [docs/signals.md](docs/signals.md) | signal handlers of the program |
| [docs/mappings.md](docs/mappings.md) | the runtime's memory and `mmap`, `mprotect`, `munmap`, `mremap` |
| [docs/wrappers.md](docs/wrappers.md) | functions of the C library and zlib that carry labels |
| [docs/memory-tags.md](docs/memory-tags.md) | labels, ASan's shadow and MTE in memory |
| [docs/fault-adaptation.md](docs/fault-adaptation.md) | going on after a fault, and checks in front of accesses that often fault |
| [docs/riscv-lp64-pure.md](docs/riscv-lp64-pure.md) | RISC-V without floating point |
| [third_party/llvm-dfsan/UPSTREAM.md](third_party/llvm-dfsan/UPSTREAM.md) | the files from LLVM and how to update them |
