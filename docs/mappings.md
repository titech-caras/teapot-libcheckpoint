# The runtime's memory

## What belongs to the runtime

- The memory for labels: one byte for each byte of the program. It is reserved at the start for the whole address layout and gets real pages only where it is used.
- 29 MiB for the memory log, the coverage list and the scratch memory, and the runtime's variables, in the sections `teapot_protected` and `teapot_protected_bss`.
- On AArch64, the place for saved registers below the stack.

If something else is already at an address that the layout needs, the program ends at the start with `Map address … failed`. Choose another layout, or let the emulator keep the addresses free (`-R`).

## The rule

A program must not map over this memory, unmap it or change its access rights. Teapot relies on that: on a wrong path, a label that would be written with the value it already has is neither logged nor written.

The runtime checks `mmap`, `mmap64`, `munmap`, `mremap`, `mprotect` and `pkey_mprotect` in rewritten code, also when they are called through a pointer. A call that would touch the runtime's memory ends the program:

```text
Teapot: mapping API refuses runtime-owned shadow/protected memory
```

- For `mmap`, only fixed addresses are checked; otherwise the kernel chooses a free one.
- Sizes are rounded as the kernel does it, for huge pages, too. Tagged addresses are compared without their tag.
- If the runtime cannot find out the page size or the tag rule, it refuses the call: `Teapot: mapping API refuses unknown mapping footprint/address transform`.
- For `mremap` and for fixed mappings of files, signals are blocked during check and call.

`mmap` and `mmap64` also label the bytes of a mapped file as input, see [wrappers.md](wrappers.md).

## What is not checked

These ways to change the runtime's memory are not supported, although nothing stops them:

- system calls made directly, pointers from `dlsym`, and calls inside libraries that are not rewritten,
- `shmat` with `SHM_REMAP`, `remap_file_pages`, `madvise` calls that drop pages, protection keys (`WRPKRU`) and `userfaultfd` write protection,
- changing the address-tagging mode of the process after the start (LAM on x86-64, the tagged-address ABI on AArch64, pointer masking on RISC-V).

## Without the check

`-DTEAPOT_SHADOW_MAPPING_ENFORCEMENT=OFF` builds a runtime without it. Teapot then logs and writes every label, and leaves the calls above to the C library, so mapped files get no input label. The two kinds of runtime have different contracts.
