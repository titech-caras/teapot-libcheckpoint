# The runtime contract

Teapot's code and this library share offsets, sizes, register numbers and addresses. The contract makes sure that both sides mean the same ones.

## The file

Configuring writes one JSON file for each archive, `lib<archive>.contract.json`. CMake compiles a small file against the library's own headers and reads the values out of the object, without running it, so this works for cross builds. Changing one of these headers configures the build again.

| Section | Content | Compared? |
|---|---|---|
| `abi` | everything that both sides use: layout of the scratch memory, the memory log and the checkpoint data, address layout and ranges for labels, label bits and register numbers, frames for reports, the places for saved registers on AArch64, coverage mode | each value, by Teapot |
| `fingerprint`, `anchor` | hash of `abi`, and the symbol that is named after it | at the link and at the start |
| `capabilities` | what this archive can do, see below | with the options of the rewrite |
| `runtime`, `provenance` | facts of this build: capacities, compiler, build type | no, except `nested_density_max` |

Teapot refuses a runtime whose `abi` differs from what it emits, and names each field.

## Capabilities

| Name | Built with |
|---|---|
| `nested`, `hashed_nested` | the archive `checkpoint_nested_hashed` |
| `coverage` | `TEAPOT_ENABLE_COVERAGE` |
| `dift_runtime` | `TEAPOT_ENABLE_DIFT_RUNTIME` |
| `shadow_mapping_enforcement` | `TEAPOT_SHADOW_MAPPING_ENFORCEMENT` |
| `riscv64_float_state` | `TEAPOT_ENABLE_RISCV_FLOAT_STATE` |
| `x64_vector_full`, `x64_vector_avx`, `x64_vector_sse` | `TEAPOT_X64_VECTOR_STATE`; without meaning on other architectures |
| `aarch64_bti_pac` | `TEAPOT_EXPERIMENTAL_AARCH64_BTI` |
| `fault_continue` | `TEAPOT_ENABLE_FAULT_CONTINUE` |
| `fault_training`, `fault_publishing` | `TEAPOT_ENABLE_FAULT_TRAINING`, `TEAPOT_ENABLE_FAULT_PUBLISHING` |
| `transient_store_guard` | `TEAPOT_ENABLE_TRANSIENT_STORE_GUARD` |

`coverage`, `fault_training`, `fault_publishing` and `shadow_mapping_enforcement` are also part of `abi`, so archives with and without them have different fingerprints.

## Link and start

- The archive defines the symbol `__libcheckpoint_contract_v2_<fingerprint>`; for nested speculation, `_hashed` follows. Every rewritten module refers to the one of its contract, so linking another archive fails with an undefined symbol.
- At the start, before all `.init_array` constructors, the runtime checks the record of every module: contract version, fingerprint, capabilities, and the same nested density in all modules. If one does not fit, or if there is no record at all, the program ends with a message that begins with `libcheckpoint:`.
- IFUNC resolvers and the `.preinit_array` entries of objects that were linked before the runtime run earlier than this check.
- The check cannot see a module without a record if another module has one.

## Changing something

- A shared number: change it here and in Teapot (`teapot/configs/runtime.py`, `teapot/configs/slots.py`). A new key goes into `cmake/RuntimeContract.cmake` and into `expected_abi` in `teapot/runtime_contract.py`.
- A convention that is not a number, for example which registers a report call may change, or how a checkpoint is entered: raise `LIBCHECKPOINT_CONTRACT_VERSION` here and `RUNTIME_CONTRACT_VERSION` in Teapot.
- The rules for labels of library calls: raise `LIBCHECKPOINT_LIBRARY_LABEL_RULES` here and `dift.library_label_rules` in Teapot.
- A new global symbol of the archive: add it to `tools/runtime_exports.json` and copy the file to `teapot/runtime_exports.json`. Teapot refuses programs that define one of these names.

`include/runtime_contract.h` describes the records.

## Entry of a checkpoint on AArch64 and RISC-V

The code at a checkpoint needs `x16` and `x17` on AArch64, `t0` and `t1` on RISC-V. Teapot keeps their values in up to two registers that are free there, and stores the rest. `checkpoint_target_metadata` says where each value is, and the runtime puts it into the saved state.

## AArch64 shadow stack

On AArch64, Teapot's code saves registers at fixed places a fixed distance below the stack pointer, 8 MiB by default. Hence the program's own stack must not grow beyond this size. `include/aarch64_shadow_stack.h` defines the distance and one place for each part of the instrumentation that can be active inside another.

`-DTEAPOT_AARCH64_SHADOW_STACK_CONFIG=/absolute/path/shadow_stack.h` selects another header. `AARCH64_SHADOW_STACK_LAYOUT` in Teapot's `teapot/configs/slots.py` must then have the same values. Write decimal numbers without leading zeros, keep the places apart, and use a size of 1 to 4095 times 4096 bytes.
