# Library functions that carry labels

The C library is not rewritten, so its code does not move labels. For the functions below, Teapot calls a wrapper of the runtime, `NAME__dift_wrapper__`, which calls the function and then sets the labels of the memory and of the result. How Teapot treats all other functions: [docs/internals.md](https://github.com/titech-caras/teapot/blob/multiarch/docs/internals.md#labels) in Teapot.

## Input

| Function | Gets the input label |
|---|---|
| start of the program | the number of arguments and the bytes of each argument, not the environment |
| `read`, `fread`, `fread_unlocked`, `fgets`, `__read_chk`, `__fread_chk`, `__fgets_chk` | the bytes that were read, also those of an incomplete last item or of a read that ends with an error |
| `getc`, `fgetc`, `getchar` | the result |
| `mmap`, `mmap64` of a file | the bytes of the file in the mapping; the rest of the mapping has no label. Only with `TEAPOT_SHADOW_MAPPING_ENFORCEMENT=ON`, the default |

The end mark that `fgets` writes has no label.

## Copies and memory

- `malloc` and `calloc` give memory without labels. `realloc` moves the labels with the data.
- `memcpy`, `memmove`, `wmemmove`, `strcpy`, `stpcpy`, `strncpy`, `strcat`, `strncat`, `strlcat`, `strdup`, `strndup` and the checked forms (`__memcpy_chk` and so on) copy the label of each byte. Padding has none.
- `memset` and `__memset_chk` give the memory the label of the value.
- The result has the label of the destination pointer. The results of `strdup`, `strndup`, `strlcat` and the allocation functions have none.

## Comparisons, searches, numbers

`memcmp`, `bcmp`, `strcmp`, `strncmp`, `strcasecmp`, `strncasecmp`, `strlen`, `strchr`, `strrchr`, `strpbrk`, `strstr`, `memchr`, `atoi`, `strtol`, `strtoll`, `strtoul`, `strtoull` and their `__isoc23_` forms. The result gets the labels of the bytes that the function had to read. A result that is a pointer also gets the label of the pointer that went in, and that of the byte or bytes searched for.

`inet_pton` gives every byte of the address that it writes the labels of the whole text.

These wrappers, and those of `memcpy`, `memset`, `strcpy`, `strcat` and `strdup`, are the ones of LLVM's DataFlowSanitizer, unchanged, in `third_party/llvm-dfsan/`. `src/dift_wrappers/dfsan_wrappers.cpp` connects them. The others are in `src/dift_wrappers/*.c`; the comments there say why.

The library needs glibc: the wrapper of `fgets` uses a function that only glibc has, because the number of bytes read cannot be found out afterwards.

## zlib

`checkpoint_dift_zlib_wrappers` has wrappers for `inflate`, `inflateInit_`, `inflateInit2_`, `inflateReset`, `inflateReset2`, `inflateResetKeep`, `inflateCopy`, `inflateEnd`, `inflateSetDictionary`, `inflatePrime` and `inflateSync`. A program that calls one of them and is rewritten with labels does not link without this library: `undefined symbol: inflate__dift_wrapper__`.

- The output gets the labels of all compressed bytes that the stream has read so far, not only of those that belong to an output byte.
- If a stream was set up in a library that is not rewritten, the wrapper does not know it. It prints a warning and gives the output all labels.
- `inflateBack`, `inflateGetHeader` and `inflateGetDictionary` write memory without labels being set.

## Adding a wrapper

1. Define it with `DIFT_WRAPPER(name, result type, parameters...)` in a file of `src/dift_wrappers/`. `dift_support.h` has the functions for labels of memory and the labels of the argument and result registers. Set the label of the result after the call.
2. Add `name__dift_wrapper__` to `tools/runtime_exports.json`, and copy the file to `teapot/runtime_exports.json` in Teapot. From then on, Teapot sends the calls to the wrapper.
3. Add `fun:name=custom` to `teapot/dfsan/teapot_abilist.txt` in Teapot, unless LLVM's `done_abilist.txt` has it. A test compares the lists with the wrappers.
4. If the result now gets another label than before, change the rule number, see [contract.md](contract.md#changing-something).
