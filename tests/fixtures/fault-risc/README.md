# Printed programs with adaptive prechecks

`aarch64.S` and `riscv64.S` are output of Teapot for a small function with two
loads that get a check: the first one uses its own destination as a scratch
register, the second one a register that is free there. In `riscv64.S` a
compressed NOP of the input comes first, so that the loads are at halfword
addresses.

The tests are thus built without Teapot. Nothing updates these files: a change
of the emitted checks needs new ones. They are built with
`TEAPOT_ENABLE_FAULT_PUBLISHING=ON` and run with the checks on and off; with
`TEAPOT_BUILD_NESTED_RUNTIME=ON`, eight rollback cases compare the output of both.
They do not cover ASan or moving between CPUs.
