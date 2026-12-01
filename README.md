# libcheckpoint

This repository contains the Teapot runtime library.  It builds x86-64,
AArch64, and RV64 variants.

`TEAPOT_BUILD_NESTED_RUNTIME=ON` also builds `checkpoint_nested_hashed` for Teapot's `--enable-nested-speculation`. Use its matching contract JSON. The runtime hashes the bytes of the file named by `argv[1]` through a separate raw-syscall open. Set `TEAPOT_NESTED_SEED=<hex u64>` to supply the seed directly. All modules must agree on the nested density j (0..3; the original module header means 0). Each doubling [2^k, 2^(k+1)) of a branch outcome's visit count gets 2^j samples: a root mispredicts when the count's low max(k-j, 0) bits are zero, and a nested visit is allowed on every visit while k <= j, else once at a hashed position in each sub-bucket of 2^(k-j) visits. j = 0 is the power-of-two schedule. `VERBOSE` statistics print the seed and density.

Hashed-mode automatic seeding reads only regular files; non-regular inputs use the no-input seed, so use `TEAPOT_NESTED_SEED` for streams.
A speculative application store that aliases the hashed site records can corrupt or rewind their tree/generation state; this inherited runtime-state aliasing limitation is accepted.

## Layout

- `include/`: public runtime headers and architecture constants.
- `src/`: C runtime implementation.
- `src/dift_wrappers/`: DIFT external-call wrappers.
- `third_party/llvm-dfsan/`: LLVM DFSan's custom libc wrappers, unmodified
  (`UPSTREAM.md` records the commit and file hashes).
- `asm/`: architecture-specific checkpoint/restore assembly.

## Build

Build the runtime with CMake and select the target architecture from the
compiler target, `CMAKE_SYSTEM_PROCESSOR`, or `-DCHECKPOINT_ARCH=...`.
Single-configuration builds default to `Release` (`-O3`); explicit `Debug`
builds remain available. Restore routines use the selected optimization level,
including fault-recovery paths, without per-function `-O0` overrides.

```shell
cmake -S libcheckpoint -B build-libcheckpoint \
  -DCHECKPOINT_ARCH=riscv64 \
  -DTEAPOT_DIFT_LAYOUT=riscv64-sv39
cmake --build build-libcheckpoint
```

### Explicit RV64 PURE profile

`TEAPOT_RISCV_PROFILE=default` retains the legacy behavior and exact contract
fields. `TEAPOT_RISCV_PROFILE=lp64-pure` is a separate, optional integer-only
profile for the RV64 IMAC/Zicsr/Zifencei/Zicond compiler baseline and
LP64 calling ABI. It refuses FP checkpoint state, FP/vector/B compiler targets,
non-RV64, and AArch64 BTI/PAC. LP64 flags alone never establish FP-free code.
zlib wrappers receive the same compiler checks.

The PURE contract fingerprints `riscv.calling_abi=lp64`,
`riscv.profile=lp64-pure`, and `riscv.fp_policy=fp-free-fail-closed`.
Default manifests receive none of these additions. After linking, run the
toolchain's `objdump -d` check on the instrumented ELF and the runtime,
wrapper and soft-float ASan libraries built by Teapot. Reject floating-point,
vector, FP-CSR and vector-CSR instructions. Sysroot providers are not scanned.
Run the instrumented program under QEMU with F/D disabled and
`-R 0x4000000000`.

A synchronous kernel SIGILL in an active checkpoint or memory-log replay writes
`Teapot: fatal lp64-pure kernel SIGILL during speculation or memlog replay` and
exits with status `128 + SIGILL` (132 on Linux), without fault training, recovery
or SIGSEGV rollback. The handler uses only async-signal-safe `write`/`_exit` on
that fatal path. Application `raise`/`kill`/`sigqueue` SIGILL and non-PURE routing
are unchanged. PURE tests use raw illegal/FP/FCSR negative encodings; legacy
LP64D floating-state checkpoint tests remain registered unchanged.
User-mode QEMU permits FCSR accesses even with F/D disabled, so the objdump
check must reject them. The signal tests use literal F/D/reserved instructions
and check SIGILL/ILL_ILLOPC, the fault address and interrupted PC.

The DIFT layout is a runtime build option.  Useful profiles include `x64-la48`,
`x64-la48-asan-new`, `aarch64-vma39`, `aarch64-vma42`, `riscv64-sv39`, and
`riscv64-sv48`, defined in `cmake/DiftLayoutData.cmake`.  Teapot takes the
selected layout from the runtime contract below.
Both configuration paths reject overlapping application/DIFT regions and DIFT
regions that intersect ASan shadow. Application ranges include some ASan-backed
addresses because instrumentation can also propagate tags for those accesses.
These static checks do not guarantee a particular loader placement is supported;
startup still rejects reservations that collide with existing mappings.

The default `checkpoint` target fixes the runtime depth to one checkpoint.  Pass
`-DTEAPOT_BUILD_NESTED_RUNTIME=ON` to also build the `checkpoint_nested_hashed` target,
then link that target with Teapot output produced with
`--enable-nested-speculation`.
The nested branch-count heuristic is capped at `MAX_CHECKPOINTS`.

## Runtime contract

Configuring writes `libcheckpoint.contract.json` (and
`libcheckpoint_nested_hashed.contract.json`) next to each archive, and `cmake --install`
installs them beside the archives. Each holds:

- `abi`: every layout fact that Teapot's emitted code and the runtime share,
  such as scratchpad, memory-history and checkpoint-metadata offsets, the DIFT
  layout with the application ranges its shadow covers, tag sizes, values and
  register indices, tag storage, report frames and the AArch64 shadow-stack
  slots, the coverage mode (`coverage`, below), and the fault-training mode and
  site-table schema. A probe compiled with the
  target compiler reads them from the headers, `sizeof` and `offsetof` (it is
  never run, so cross builds work). The `fingerprint` hashes this section.
- `capabilities`: what the archive provides (nested speculation, BTI+PAC, DIFT
  shadow set-up, how much x64 vector state it saves at least: full, AVX or SSE,
  coverage, RISC-V FP state, fault training). The legacy RISC-V profile requires
  FP state for rewrites with checkpoints: without it a rollback does not restore the
  floating-point registers or FCSR (`-DTEAPOT_ENABLE_RISCV_FLOAT_STATE=ON`).
  The explicit PURE profile above uses integer-only codegen, the post-link
  objdump check and a fatal speculative SIGILL path instead.
- `runtime` and `provenance`: facts of the runtime alone and the build, which
  are never compared.

Pass the file of the archive you link to Teapot with `--runtime-contract`.
Teapot refuses an ABI it does not emit, naming each field, and options the
archive cannot serve. Each rewritten module then carries a record that refers to
`__libcheckpoint_contract_v2_<fingerprint>`, which only an archive with the same
ABI defines, so a mismatched link fails; a note keeps the record under
`--gc-sections`. At start-up the runtime refuses a program with no record,
another fingerprint or a capability this archive lacks. It checks from its
`.preinit_array` entry, so before every `.init_array` constructor, but after the
`.preinit_array` entries of objects linked before it and after IFUNC resolvers
(`include/runtime_contract.h`).
Conventions that are not numbers, such as report-call clobbers and the
checkpoint entry protocol, are covered by the contract version: changing one
means bumping `LIBCHECKPOINT_CONTRACT_VERSION` in the runtime and in Teapot.

### Fault training (infrastructure only)

`-DTEAPOT_ENABLE_FAULT_TRAINING=ON` enables signal-safe counting for explicit
training-only site tables; the default is OFF. This mode has a different ABI
anchor, so it cannot silently replace an archive built with training disabled.
It emits no executable slots or guards and performs no text writes.

Tables are read-only and self-relative. Version 2's 16-byte entries describe
the patchable access, stub, exact copied-access PC and instruction length (no
NOP slots). Originals and copies share one counter and pending event. Counters
and pending events live in
protected, non-rollback NOBITS storage. The runtime validates all metadata and
builds a read-only registry before application constructors. Only registered
SIGSEGV MAPERR/ACCERR data-access PCs in an active checkpoint, outside memory
replay, train. Copy PCs are indexed separately, sorted and read-only; an exact
copy fault is still transient. Special MTE/BTI/PAC and user-sent faults are not
counted. Sites require one branch-sized data instruction, copy equivalence,
non-overlap, reach and alignment. PC/SP/FP-relative and
segmented accesses are not covered by this format.

`TEAPOT_FAULT_ADAPTATION=0` disables training at start-up (unknown values also
disable it). A capable build otherwise trains the explicitly registered sites.
The low-address slice is separately startup-verified and disabled on any
unknown fact; no guard consumes it in this stage. Later low mappings or
capability/personality changes are unsupported with adaptation enabled.
Module metadata must remain loaded for the process lifetime.

Links carrying tables require `-Wl,-z,separate-code`, so readonly tables are
not mapped executable. Training-enabled CMake targets export this option;
direct archive users must pass it. Runtime startup validates registered site
metadata before enabling training; no standalone final-ELF validator is provided.

### Software-mode layout

Software mode needs no special layout. Its indirect-target check in the
speculative copy tests only the marker pair at the target, for branches, calls
and returns alike, so an ordinary link works. Uninstrumented code carries no
pair and rolls back; a target whose pair load faults rolls back through the
signal handler. The `aarch64-bti-pac` target keeps its guarded-copy script,
`cmake/AArch64Bti.ld`.

With `BUILD_TESTING=ON`, CTest includes signal tests and real checkpoint-entry
probes for capacity, counter rollover, timing classification, and memory-history
recovery after a read-only destination faults. Entry probes
build the runtime sources with `TIME` in both default and nested modes; this
does not enable those options in the ordinary `checkpoint` target.
On AArch64, an additional entry probe checks actual `PROT_BTI` fault recovery
and original-handler forwarding. It verifies memory history, DIFT tags, selected
GPRs and the instruction counter; missing hardware/OS enforcement is an explicit
CTest skip. The nested variant creates an inner checkpoint at an initialized
depth-one state, not a live outer checkpoint chain. Recovery code remains
unguarded, so this is not validation of a BTI target-identification backend.
Cross-compiled tests need a suitable `CMAKE_CROSSCOMPILING_EMULATOR` launcher,
including the address-space reservation required by QEMU.
Teapot owns SIGSEGV, SIGILL, SIGFPE and SIGBUS while enabled; the experimental
AArch64 BTI build also owns SIGTRAP.
Rewritten calls to `sigaction`, `signal`, the BSD aliases `bsd_signal` and
`ssignal`, the SysV aliases `sysv_signal` and `__sysv_signal`, and `sigset`
update the application's saved action for these signals. BSD-style installers
use `SA_RESTART`; changes made through `siginterrupt` are not modeled.
For owned signals, `sigset(sig, SIG_IGN)` still leaves the runtime handler
installed without `SA_RESTART`, so delivery may interrupt a blocking syscall
with `EINTR` even though the application action is ignore. Direct `sigaction`
calls from libc, ASan or an unrewritten DSO can replace Teapot's handler. Other
signals retain libc behavior.
The single-threaded runtime reserves a guarded alternate signal stack with the
kernel-reported signal-frame minimum plus 64 KiB of handler space (at least
`SIGSTKSZ` is reserved for the frame on older kernels). This avoids overflowing
old libc's fixed `SIGSTKSZ` during out-of-simulation diagnostics and forwarding.
Every handler runs on that stack. A rewritten `sigaltstack` call is validated
by the kernel and recorded, and later calls report the application's stack,
but the runtime's stack stays installed. A handler that needs more than the
64 KiB budget is not supported.
ASan-only tests are registered only when a real executable link probe succeeds,
including in cross builds. Static-only configurations omit those tests explicitly;
they still run the non-ASan runtime tests, not a substitute shadow mapper.
Report-suppression tests cover page boundaries and permission failures, including
simulated 64 KiB pages. Suppression uses the runtime page size and `/proc/self/maps`
to restore the affected pages' original read/write/execute permissions. Failure to
restore those permissions terminates the process.
The optional `HF_TEAPOT_REPORT_FD` channel attributes gadgets only to the launched
process; fork children report to stderr, close the channel and remove its environment
setting, and the channel descriptor is closed on exec.
Reporting uses bounded protected storage and syscall I/O, without heap-backed
streams or libc formatting. ASan's `snprintf` interceptor rejects poisoned output
buffers. Tests cover the full report format, poisoned storage, partial/interrupted
I/O and long maps records. Unreadable permissions leave the call unchanged with
a warning; permissions are never guessed. The repaired AArch64 MTE runtime passes
all 120 libhtp test_fuzz inputs under QEMU; native MTE is a separate gate.
The x64 report-state test links ASan and poisons the runtime scratch stack, so
libc output buffers accidentally placed there are caught by the test.
For GCC 13+ ASan, configure `-DTEAPOT_DIFT_LAYOUT=x64-la48-asan-new` for this
test. CTest disables it for GCC 13+ with the legacy `x64-la48` layout, which can
abort during preinitialization; a disabled test is not validation. Under a tracing
launcher, run CTest with `ASAN_OPTIONS=detect_leaks=0:abort_on_error=1`.
Most libc wrappers are LLVM DFSan's custom wrappers (`dfsan_custom.cpp`), built
unmodified in `src/dift_wrappers/dfsan_wrappers.cpp` with a replacement
`dfsan_platform.h` that maps DFSan's 8-bit labels onto Teapot's tag shadow, and
with DFSan's `strict_data_dependencies` off: a length, comparison or search
result carries the tags of the bytes it read. Bridges named `NAME__dift_wrapper__`
pass the argument registers' tags to `__dfsw_NAME` and store its result label.
The C compiler builds this unit as C++ (`-x c++`, so a C++ front end such as
`cc1plus` must be installed for the target), and `llvm-objcopy`, or else the
toolchain's `objcopy`, keeps only the bridges global. The comparison wrappers
compute their results themselves: the sign always matches libc, the magnitude is
the byte difference. Teapot's own wrappers are the taint sources, the allocator
(`malloc`, `calloc` and `realloc` clear or move the shadow, as DFSan's allocator
does), the fortified `_chk` copies and `strncpy`, whose DFSan wrapper reads past
`n`. The DFSan wrapper tests compare results with libc, including bytes >= 0x80
and C23 `strtol` prefixes, and check each label rule.
Libc wrapper tests compare return values, failure behavior, destination bytes,
and tag-update ranges, including fortified-call bounds and string terminators.
Block-input tests also cover partial `fread` elements, pipes and stream errors;
the wrappers tag the copied tail without changing the returned item count.
Line-input tests cover embedded NULs, carriage returns/newlines, EOF, partial
errors and preexisting stream flags. The `fgets` wrapper uses glibc's exported
`_IO_getline` count, since scanning the result cannot recover these write bounds.
It preserves [glibc's fgets error/termination contract](https://github.com/bminor/glibc/blob/master/libio/iofgets.c),
tags copied input bytes even on partial failure, and clears only an actually
written terminator. This wrapper requires glibc, not an interposed replacement
with different semantics; it does not model `__fgets_chk`.
The optional zlib wrappers require zlib 1.2.6 or later. `inflate` tags only the
produced output interval, using a conservative union of consumed-input tags
retained across calls. This is not exact compressed-byte provenance. Init/reset,
copy/end, dictionary, prime and sync calls maintain that state; ResetKeep retains
history. Output cursors retain their own pointer dependencies. Checksum tags are
conservative across resets because raw mode can leave `adler` unchanged.
All stream lifecycle calls must reach the wrappers: calls hidden inside other
uninstrumented libraries are not intercepted. A missing stream record warns
and uses all tag bits; metadata allocation failure aborts rather than losing
provenance silently. The runtime remains single-threaded. `inflateBack` and
`inflateGetHeader`/`inflateGetDictionary` output effects are not modeled.
The zlib tests compare actual output/status against unwrapped zlib and check
byte tags, unused tails, buffered output, stream lifetimes, dictionaries, partial
errors and protected-page boundaries on each supported ISA.

### Owned mappings and unchanged software-tag stores

The default `TEAPOT_SHADOW_MAPPING_ENFORCEMENT=ON` contract provides capability
`shadow_mapping_enforcement` (`0x400`). It enables Teapot's per-write no-op
elision only for complete 1/2/4/8-byte chunks inside successfully created,
anonymous private, normal read/write software-DIFT shadow mappings. The runtime
records these mappings, separately classifying helper stacks and protected
runtime storage as owned but **not** DIFT shadow. Published readiness, registry
bounds and valid memory-history position/capacity are required. Every old shadow
load still executes. Equality to that load, not to a pre-window value, skips
both the log entry and the store. A changed value keeps the existing log-field,
top-publication and mutation ordering; rollback remains LIFO. Queue application
and clearing, replay flush boundaries and MTE allocation-tag history are unchanged.
If the complete proof is unavailable, the original eager path remains, including
its readable-but-non-writable-shadow store fault.

Programs must not modify Teapot-owned mappings or their accessibility. The
single-threaded runtime owns these mappings for its lifetime; its normal DIFT
pages remain writable and are neither MMIO nor atomic/shared synchronization
storage. Teapot retargets the imported symbol identities for `mprotect`,
`pkey_mprotect`, `munmap`, `mremap`, `mmap` and `mmap64` throughout the rewritten
module, including constructor and function-pointer references. Protection/unmap
requests and old/fixed-new remap ranges are checked; only fixed-address mmap
requests can replace an existing owned mapping. An overlap aborts with a clear,
allocation-free diagnostic before reaching libc's mapping operation. The
runtime archive itself is not rewritten: legitimate internal mapping/permission
changes retain their original libc binding, and internal raw fault-publisher
syscalls also remain usable. There is no application-wide exemption switch.

Huge-page footprints use the encoded `MAP_HUGETLB` size, allocation-free
`/proc/meminfo` default-size discovery, hugetlbfs `fstatfs`, or the source VMA's
hugetlb status/page size in `/proc/self/smaps`. THP does not inflate a syscall
footprint. Fixed equal-length multi-VMA remaps also inspect the final source
segment, protecting the union of first-VMA and final-hugetlb-tail rounding across
the Linux ABI variants. Unknown required metadata fails closed, not by assuming 4-KiB pages.
Unrelated ordinary calls preserve the original result and errno. Address checks
follow the particular syscall: protection/unmap/old-remap addresses use x64's
queried LAM mask, A64's Linux `untagged_addr` transform, or RV64's queried actual
PMLEN and tagged-ABI enable state. Fixed mmap/new-remap addresses are not
blanket-masked. An uncertain A64 tagged fixed-address request is refused because
the relevant kernel ABI changed in 5.6; canonical addresses are not version-gated.
Unknown address transforms also refuse. The post-startup address-mode stability
rule is specified with the unsupported routes below.
If the x64 query fails, only independently proved LAM hardware absence permits
identity fallback. RV64 supports exactly the current PMLEN set `{0,7,16}`: a
failed mode query permits only operands unchanged by **every** transform in
that set, including sign extension. Other operands and reported future modes
fail closed. An invalid canonical address still reaches libc/kernel unchanged
when its transform and nonoverlapping footprint are proved.

File-backed fixed mappings and source-VMA-inspected remaps keep classification
and the original mapping call inside one raw signal-mask critical section;
default anonymous huge-page-size discovery does likewise. This prevents a
handler from replacing a descriptor or source VMA after it was classified.
The previous mask is restored, allowing deferred delivery, while preserving
the mapping call's result and errno. Ordinary anonymous non-huge mappings,
non-fixed mmap calls, protection changes and unmapping acquire no such guard.
Loader-internal mappings in `ld.so`/`dlopen` do not pass through these wrappers.
All catchable signals are temporarily masked; a fault-number exception would
also admit user-generated signals and reopen the handler race. Application
synchronous faults are not diverted or reconstructed by this feature. The
bounded runtime query/call path uses valid internal buffers and performs no
new faulting application-memory access; hardware faults inside that masked
runtime path are not claimed mask-independent. Failure to restore the mask
terminates rather than returning with a silently changed signal mask.

This is whole-module libc-symbol mediation, not universal OS interposition.
Unmediated mutation or accessibility changes on owned ranges are unsupported,
including raw application syscalls, `dlsym`-obtained pointers, calls inside
unrewritten DSOs, `shmat(SHM_REMAP)`, `remap_file_pages`, destructive `madvise`
variants, PKRU/`WRPKRU` changes and userfaultfd write protection. Their unrelated
uses are not rejected merely because a program imports the APIs. The program
rule covers these routes even though there is no preload/seccomp interposer.

In an enforcing runtime (`shadow_mapping_enforcement=1`), the tagged-address
mode (RV PMLEN, A64 tagged-address ABI, x64 LAM) must not change after startup;
doing so is unsupported, like unmediated mapping calls. This rule applies
regardless of the separate fault-adaptation setting. Ordinary `mprotect`,
`pkey_mprotect` and `munmap` keep their existing no-extra-signal-mask behavior.

Configure `TEAPOT_SHADOW_MAPPING_ENFORCEMENT=OFF` for the explicit eager mode.
Legacy contracts lacking the capability also emit the old eager replay; an
enforcing emitter must not link or start with an unenforcing runtime. The
capability, registry ABI and fingerprint are part of component-cache identity.

Shadow-tag instrumented binaries must link ASan.  Libcheckpoint expects ASan
shadow memory to exist; there is no fallback ASan shadow mapper.  Runtime
metadata lives in `teapot_protected` and `teapot_protected_bss`, both poisoned
through ASan in shadow-tag mode. The shared `asm/storage.S` reserves the 29 MiB
memory history, guard list and scratchpad as NOBITS; initialized pointers stay
in C's data section. This reduces file size, not the virtual reservation, and
requires no linker script. MTE mode leaves runtime metadata untagged.
Protected-section declarations use `LIBCHECKPOINT_ASSERT_PROTECTED` to check
whole 8-byte granules and preserve stronger type alignment, such as XSAVE's
64 bytes. Byte arrays need explicit alignment. The runtime also validates section
bounds rather than extending poison into neighboring data.
Keep direct runtime accesses in libcheckpoint code; do not use intercepted libc
memory routines such as `memcpy` on protected metadata.
A coverage build requires the fuzzer at link time. It refers to honggfuzz's
`hfuzz_trace_pc` (called at each outermost checkpoint) and to the Sanitizer
Coverage callbacks `__sanitizer_cov_trace_pc_guard_init` and
`__sanitizer_cov_trace_pc_guard` as ordinary undefined symbols and defines no
fallback, so a program linked without a provider fails to link rather than
silently losing its coverage; an ordinary build refers to none of them. Link
`libhfuzz.a` (then `libhfcommon.a`) after this archive: one libhfuzz module
defines all three, and GNU ld extracts it for these references only from an
archive listed later (`ld.lld` from either order; `hfuzz-cc` also forces it in
with `-Wl,-u,LIBHFUZZ_module_instrument`). ASan's shared runtime defines weak
Sanitizer Coverage callbacks of its own, which libhfuzz's replace, but not
`hfuzz_trace_pc`. The tests link `tests/coverage_provider.c`, which records the
calls, in place of libhfuzz. The coverage mode is part of the contract: with
`-DTEAPOT_ENABLE_COVERAGE=ON` (the default with `hfuzz-clang` or `hfuzz-gcc`)
the ABI key `coverage` is 1 and every rollback replays the speculative coverage
guards into `__sanitizer_cov_trace_pc_guard`. Teapot reads the mode from the
contract when it rewrites: it emits the guard pushes for such a runtime and
none for an ordinary one, which would only discard them. The two builds have
different fingerprints, so a module rewritten for one mode does not link with,
or start on, an archive of the other. Nothing at run time, such as an
environment variable, changes the mode.

AArch64 can optionally store Teapot ASan-style tags in MTE allocation tags:

```shell
cmake -S libcheckpoint -B build-libcheckpoint \
  -DCHECKPOINT_ARCH=aarch64 \
  -DTEAPOT_DIFT_LAYOUT=aarch64-vma42 \
  -DTEAPOT_AARCH64_TAG_STORAGE=mte
```

This must match Teapot instrumentation produced with
`--aarch64-tag-storage=mte`.  MTE is used only as compact metadata storage:
libcheckpoint enables tagged addresses with no tag-check fault mode, and Teapot
instrumentation explicitly loads allocation tags and branches in software.
MTE stores four tag bits per 16-byte granule; AArch64 MTE mode treats matching
logical and allocation tags as unpoisoned, and mismatches as poisoned.  At
startup, libcheckpoint applies `PROT_MTE` to anonymous writable mappings within
the selected DIFT app ranges, without sweeping them to write zero tags. Ordinary
file-backed globals and the protected runtime section remain untagged; unlike
shadow mode, MTE mode does not detect accesses to runtime metadata through
poison tags. Do not link ASan in MTE mode unless another experiment needs it.
The provided Teapot Docker image also contains an MTE-capable arm64 glibc
sysroot at `/opt/aarch64-mte-sysroot`.  Its malloc MTE support can be enabled
with `GLIBC_TUNABLES=glibc.mem.tagging=1`.

## Optional Wrappers

The core runtime includes the libc DIFT wrappers.  The wrappers that require
an extra library can be built as an opt-in companion target:

- `checkpoint_dift_zlib_wrappers`: wrappers that require zlib.

Only link these libraries when the instrumented binary references the matching
`__dift_wrapper__` symbols.

## Architecture Notes

RV64 does not assume floating-point registers are available.  Build with
`-DTEAPOT_ENABLE_RISCV_FLOAT_STATE=ON` only for targets that provide the
floating-point state Teapot should checkpoint.

AArch64 and RV64 checkpoint sites reserve `x16`/`x17` and `t0`/`t1`,
respectively.  Teapot keeps their values in up to two LRA-selected spare
registers and first-spills only the remainder.  The runtime uses the source
offsets in `checkpoint_target_metadata` to repair the canonical checkpoint
slots, so Teapot and libcheckpoint revisions must keep this entry convention
in sync.

For RISC-V Sv39 qemu user-mode smoke tests, reserve the low user virtual address
space:

```shell
qemu-riscv64 -R 0x4000000000 -L /usr/riscv64-linux-gnu ./a.inst input.txt
```

For AArch64 qemu user-mode smoke tests, use `aarch64-vma42` for MTE mode.  The
smaller `aarch64-vma39` profile can place DIFT shadow memory where the dynamic
loader or stack lives under qemu user-mode.

```shell
qemu-aarch64-mte -cpu max -R 0x40000000000 -s 33554432 -L /opt/aarch64-mte-sysroot ./a.inst input.txt
```

The AArch64 first-spill fallback uses fixed shadow-stack frames below the
application stack.  Instrumentation passes that can nest must use distinct
frame offsets and scratchpad save windows.
Size and slot constants are defined in `include/aarch64_shadow_stack.h` (8 MiB
by default). `-DTEAPOT_AARCH64_SHADOW_STACK_CONFIG=/absolute/path/shadow_stack.h`
selects an alternate header; Teapot's table (`teapot/configs/slots.py`) must then
hold the same values, or the contract check refuses the rewrite and names the
slots that differ.

`cmake --install` installs the selected header in `include/` and the DIFT
profiles in `share/libcheckpoint/DiftLayoutData.cmake` (the `checkpoint-config`
install component exports just these two files).

Keep numeric definitions decimal (no leading zeroes) and spill slots disjoint. The current
single-instruction SP adjustment supports 1-4095 multiples of 4096 bytes;
16 MiB is rejected, not silently emitted as 8 MiB. The configured size must
cover the application's maximum stack use. Independent size/control/report
CMake overrides that disagree with the shared header are rejected.
