#include "checkpoint.h"
.text
.globl early_checkpoint_probe
.type early_checkpoint_probe, %function
early_checkpoint_probe:
#if defined(__aarch64__)
    stp x16, x17, [sp, #-16]!
    /* Include the call-site spill, not only the runtime entry's shadow read. */
    sub x16, sp, #(AARCH64_SHADOW_STACK_SIZE >> 12), lsl #12
    stp x16, x17, [x16, #AARCH64_SHADOW_STACK_CONTROL_OFFSET]
    ldr x17, =checkpoint_target_metadata
    adr x16, .Lresume
    str x16, [x17, #CHECKPOINT_TARGET_RETURN_ADDR]
    str x16, [x17, #CHECKPOINT_TARGET_TRAMPOLINE_ADDR]
    mov x16, #-1
    str x16, [x17, #CHECKPOINT_TARGET_FIXED_REG0_SOURCE]
    str x16, [x17, #CHECKPOINT_TARGET_FIXED_REG1_SOURCE]
    b make_checkpoint_aarch64
.Lresume:
    ldr x16, =early_callback_marker
    eor x16, x16, #DIFT_XOR_MASK
    strb wzr, [x16]
    ldp x16, x17, [sp], #16
    ret
#else
#error "This regression exercises the AArch64 preinit callback ABI"
#endif
.size early_checkpoint_probe, .-early_checkpoint_probe
.section .note.GNU-stack,"",%progbits
