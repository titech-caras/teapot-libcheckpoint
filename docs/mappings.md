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
- The kernel rounds sizes up to whole pages, and with huge pages `mremap` and `mmap` can reach further than the request. The runtime does not ask for the page size. It takes the largest huge page that can begin inside the request, at most 16 GiB. So it can refuse an `mremap`, or a fixed `mmap` of a file or of huge pages, that ends shortly before the runtime's memory and would have been harmless.
- A tag in the upper bits of an address is ignored.

`mmap` and `mmap64` also label the bytes of a mapped file as input, see [wrappers.md](wrappers.md).

## What is not checked

These ways to change the runtime's memory are not supported, although nothing stops them:

- system calls made directly, pointers from `dlsym`, and calls inside libraries that are not rewritten,
- `shmat` with `SHM_REMAP`, `remap_file_pages`, `madvise` calls that drop pages, protection keys (`WRPKRU`) and `userfaultfd` write protection.
