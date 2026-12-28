# Labels and marks in memory

Teapot keeps two kinds of information about memory: labels say where a byte comes from, marks say whether it may be accessed at all.

## Labels

A label is one byte; [Teapot's README](https://github.com/titech-caras/teapot/blob/multiarch/README.md#reading-a-report) explains its bits. The label of the byte at address `A` is at `A XOR mask`. A layout gives the mask and up to five address ranges that a program can use. `cmake/DiftLayoutData.cmake` defines the layouts, and CMake refuses one in which labels, program and ASan's shadow overlap. Which one to choose: [Teapot's list](https://github.com/titech-caras/teapot/blob/multiarch/docs/architectures.md#address-layouts).

A layout that CMake accepts can still collide with something at run time, see [mappings.md](mappings.md). Between two label areas there can be addresses that belong to neither; the runtime reserves them so that the program does not get them from `mmap`.

The labels of the general registers are in `dift_reg_tags`, one byte each.

## Marks in ASan's shadow

By default, the marks are those of AddressSanitizer: its allocator marks the surroundings of heap blocks, Teapot marks return addresses, and the runtime marks its own data. The program must be linked with ASan. The runtime ends a program without it: `Teapot instrumented binaries must be linked with AddressSanitizer`.

For changes to this library: ASan checks the arguments of functions such as `memcpy` and `snprintf`. Access the variables in `teapot_protected` and `teapot_protected_bss` directly, not through such functions. `LIBCHECKPOINT_ASSERT_PROTECTED` checks that a variable fills whole units of 8 bytes; byte arrays need an explicit alignment.

## Marks in memory tags (MTE)

With `TEAPOT_AARCH64_TAG_STORAGE=mte` and `teapot --aarch64-tag-storage=mte`, the marks are in the CPU's allocation tags, 4 bits for 16 bytes. An access is good if the tag in the pointer equals the tag of the memory. Teapot's code loads the tag and compares it; the runtime switches tagged addresses on and tag faults off. ASan is not needed.

At the start, the runtime allows tags (`PROT_MTE`) for the writable memory of the process that does not come from a file: heap, stack, anonymous mappings. It does not change existing tags. Global variables from the program file and the runtime's own data keep tag 0, as do pointers that do not come from `malloc`. So, unlike with ASan, a wrong path that reaches the runtime's data through such a pointer is not noticed. `malloc` sets tags if the C library supports it: `GLIBC_TUNABLES=glibc.mem.tagging=1`.

On a CPU without MTE the program ends with `TEAPOT_AARCH64_MTE_TAG_STORAGE requires AArch64 MTE support`.
