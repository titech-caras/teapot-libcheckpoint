/* Match Teapot's early-runtime component layout for the callback regression. */
SECTIONS
{
  .preinit_array : ALIGN(8)
  {
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP (*:checkpoint.c.o(.preinit_array))
    KEEP (*(.preinit_array))
    PROVIDE_HIDDEN (__preinit_array_end = .);
  }
}
INSERT BEFORE .init_array;
