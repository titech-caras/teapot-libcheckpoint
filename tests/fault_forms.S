/* One access of every form that a wrong path must complete as if memory held 0
 * (fault_forms.c), and a fault-continue table with one site for each. */
#include "checkpoint.h"
#include "fault_continue.h"
#include "fault_forms.h"

	.section .rodata
	.balign 8
	.globl fault_forms, fault_forms_end
fault_forms:
	.previous
	.section teapot_fault_continue, "a", @progbits
	.balign 8
fault_forms_table:
	.long TEAPOT_FC_MAGIC
	.short TEAPOT_FC_VERSION, TEAPOT_FC_HEADER_SIZE
	.long TEAPOT_FC_SITE_ENTRY_SIZE, (fault_forms_sites_end - fault_forms_sites) / TEAPOT_FC_SITE_ENTRY_SIZE
	.long TEAPOT_FC_GEN_ENTRY_SIZE, 0, 0, 0
fault_forms_sites:
	.previous
	.section teapot_contract, "a", @progbits
	.balign 8
	.long TEAPOT_FC_MAGIC
	.short TEAPOT_FC_VERSION, TEAPOT_FC_RECORD_KIND
	.long 32, 1, 0, 0
	.quad fault_forms_table
	.previous

/* `expected` is what the path does at the access; dest, part and extra are those of the site. */
.macro FORM kind, expected, dest, part, extra, instruction:vararg
97:	\instruction
98:	jmp fault_forms_done
	.pushsection .rodata.str1.1, "aMS", @progbits, 1
99:	.asciz "\instruction"
	.popsection
	.pushsection .rodata
	.quad 99b, 97b
	.long \kind, \expected
	.popsection
	.pushsection teapot_fault_continue, "a", @progbits
	.long 97b - ., 98b - ., 0
	.byte \kind, 0, 0, 0xff, 0, 0xff, 0xff, \dest, 0xff, 8
	.short 0
	.long 0
	.byte \part, \extra
	.short 0
	.popsection
.endm
#define LOAD(...) FORM TEAPOT_FC_KIND_LOAD, FAULT_FORM_GOES_ON, 0xff, 0, 0, __VA_ARGS__
#define PLAIN(dest, part, extra, ...) FORM TEAPOT_FC_KIND_LOAD, FAULT_FORM_GOES_ON, dest, part, extra, __VA_ARGS__
#define RMW(...) FORM TEAPOT_FC_KIND_RMW, FAULT_FORM_GOES_ON, 0xff, 0, 0, __VA_ARGS__
#define ENDS(...) FORM TEAPOT_FC_KIND_LOAD, FAULT_FORM_ENDS, 0xff, 0, 0, __VA_ARGS__

	.text
/* RAX, R12 and R13 hold the address, RCX the address - RSP, R8 (address - 16) / 8. */
	/* Handled from the table alone. */
	PLAIN(3, 0, 0, movq (%rax), %rdx)
	PLAIN(0, 0, 0, movq (%rax), %rax)
	PLAIN(3, 1, 0, movb (%rax), %dl)
	PLAIN(3, 3, 0, movb (%rax), %dh)
	PLAIN(3, 2, 0, movw (%rax), %dx)
	PLAIN(3, 0, 0, movzbl (%rax), %edx)
	PLAIN(3, 0, 0, movswq (%rax), %rdx)
	PLAIN(3, 0, 0, movslq (%rax), %rdx)
	PLAIN(3, 0, 0x12, cmovcq (%rax), %rdx)
	PLAIN(3, 0, 0x13, cmovncq (%rax), %rdx)
	/* Flags alone. */
	LOAD(cmpb $1, (%rax))
	LOAD(cmpb $0x7f, 0x11(%rax))
	LOAD(cmpw $0x1234, (%rax))
	LOAD(cmpl $5, 0x10(%rax))
	LOAD(cmpq $-0x12345678, (%rax))
	LOAD(cmpq %rdx, (%rax))
	LOAD(cmpq (%rax), %rdx)
	LOAD(cmpb (%rax), %dh)
	LOAD(cmpb %r9b, (%rax))
	LOAD(testb $1, (%rax))
	LOAD(testl $0x80000000, (%rax))
	LOAD(testq %rdx, (%rax))
	LOAD(btl $3, (%rax))
	LOAD(comisd (%rax), %xmm0)
	LOAD(ucomiss (%rax), %xmm1)
	LOAD(ptest (%rax), %xmm0)
	/* Every way to write the address. */
	LOAD(cmpl $5, (%rsp,%rcx))
	LOAD(cmpl $5, 0x10(%rsp,%rcx))
	LOAD(cmpl $5, 0x10(,%r8,8))
	LOAD(cmpl $5, (%r12))
	LOAD(cmpl $5, (%r13))
	LOAD(cmpl $5, 0x20(%r13))
	LOAD(cmpl $5, 0x7ffffff0-0x7fffffe0(%r12,%r11,2))
	LOAD(cmpl $5, %ds:(%rax))
	/* A register and the flags. */
	LOAD(addq (%rax), %rdx)
	LOAD(andq (%rax), %rax)
	LOAD(addb (%rax), %dh)
	LOAD(addw (%rax), %r9w)
	LOAD(orl (%rax), %ebx)
	LOAD(adcq (%rax), %rdx)
	LOAD(sbbl (%rax), %edx)
	LOAD(andq (%rax), %rdx)
	LOAD(subb (%rax), %dl)
	LOAD(subq (%rax), %r9)
	LOAD(xorl (%rax), %r9d)
	LOAD(imulq (%rax), %rdx)
	LOAD(imulq (%rax), %rax)
	LOAD(imull $100, (%rax), %ebx)
	LOAD(imulw $0x1234, (%rax), %bx)
	LOAD(mull (%r13))
	LOAD(imulq (%r13))
	LOAD(bsrq (%rax), %rdx)
	LOAD(bsfl (%rax), %edx)
	LOAD(popcntq (%rax), %rdx)
	/* A part of a vector register, or a calculation. */
	LOAD(movups (%rax), %xmm0)
	LOAD(movdqa (%rax), %xmm9)
	LOAD(movsd (%rax), %xmm1)
	LOAD(movhps (%rax), %xmm0)
	LOAD(movlpd (%rax), %xmm1)
	LOAD(pinsrw $3, (%rax), %xmm0)
	LOAD(cvtsi2sdl (%rax), %xmm0)
	LOAD(cvtss2sd (%rax), %xmm1)
	LOAD(cvttsd2siq (%rax), %rdx)
	LOAD(addsd (%rax), %xmm0)
	LOAD(mulss (%rax), %xmm1)
	LOAD(paddq (%rax), %xmm0)
	LOAD(pxor (%rax), %xmm1)
	LOAD(pcmpeqb (%rax), %xmm0)
	LOAD(punpcklwd (%rax), %xmm0)
	LOAD(shufps $0x4e, 0x40-0x40(%rax), %xmm1)
	LOAD(pmovsxwd (%rax), %xmm0)
	LOAD(prefetcht0 (%rax))
	/* Dropped in memory; the flags are those of the operation on 0. */
	RMW(addl $1, (%rax))
	RMW(addq %rdx, (%rax))
	RMW(subl $1, (%rax))
	RMW(orb %dl, (%rax))
	RMW(andw $0x1234, (%rax))
	RMW(xorq %r9, (%rax))
	RMW(adcl $0, (%rax))
	RMW(incl (%rax))
	RMW(decl (%rax))
	RMW(negq (%rax))
	RMW(notb (%rax))
	RMW(shll $3, (%rax))
	RMW(sarw (%rax))
	RMW(rolb $1, (%rax))
	RMW(btsl $4, (%rax))
	/* The path ends: a division by the 0, and a bit string, whose register moves the address. */
	ENDS(divl (%r13))
	ENDS(idivq (%r13))
	ENDS(btq %rdx, (%rax))
	.section .rodata
fault_forms_end:
	/* These need a processor with AVX2, BMI2 and FMA. */
	.globl fault_forms_avx_end
	.text
	LOAD(vmovdqu (%rax), %ymm0)
	LOAD(vpaddd (%rax), %ymm1, %ymm0)
	LOAD(vaddss (%rax), %xmm1, %xmm0)
	LOAD(vpshufb (%rax), %xmm0, %xmm1)
	LOAD(vpblendvb %ymm1, (%rax), %ymm0, %ymm1)
	LOAD(vinserti128 $1, (%rax), %ymm1, %ymm0)
	LOAD(vbroadcastss (%rax), %ymm1)
	LOAD(vfmadd231ps (%rax), %ymm0, %ymm1)
	LOAD(shlxq %rdx, (%rax), %rbx)
	LOAD(rorxl $5, (%rax), %ebx)
	LOAD(andnq (%rax), %rdx, %rbx)
	LOAD(tzcntq (%rax), %rdx)
	LOAD(lzcntl (%rax), %edx)
	ENDS(vpgatherdd %ymm0, (%rax,%ymm1,4), %ymm2)
	.section .rodata
fault_forms_avx_end:
	.section teapot_fault_continue, "a", @progbits
fault_forms_sites_end:

/* void fault_forms_run(const void *access, int wrong_path): the registers from
 * fault_forms_in, the access, then all of them to fault_forms_out. */
	.text
	.globl fault_forms_run
	.type fault_forms_run, @function
fault_forms_run:
	pushq %rbx
	pushq %rbp
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
	subq $8, %rsp
	movl %esi, wrong_path(%rip)
	movq %rdi, access(%rip)
	testl %esi, %esi
	jz .Lstart
	leaq .Lstart(%rip), %rax
	movq %rax, checkpoint_target_metadata+CHECKPOINT_TARGET_TRAMPOLINE_ADDR(%rip)
	leaq .Lreturn(%rip), %rax
	movq %rax, checkpoint_target_metadata+CHECKPOINT_TARGET_RETURN_ADDR(%rip)
	jmp make_checkpoint_x64
.Lstart:
	leaq fault_forms_in(%rip), %r15
	cmpl $0, fault_forms_avx(%rip)
	je 1f
	vmovdqu FAULT_FORMS_YMM0(%r15), %ymm0
	vmovdqu FAULT_FORMS_YMM1(%r15), %ymm1
1:	movups FAULT_FORMS_YMM0(%r15), %xmm9
	cmpl $0, fault_forms_avx(%rip)
	jne 1f
	movups FAULT_FORMS_YMM0(%r15), %xmm0
	movups FAULT_FORMS_YMM1(%r15), %xmm1
1:	movq FAULT_FORMS_RAX(%r15), %rax
	movq %rax, %r12
	movq %rax, %r13
	movq %rax, %rcx
	subq %rsp, %rcx
	leaq -16(%rax), %r8
	shrq $3, %r8
	xorl %r11d, %r11d
	movq $FAULT_FORMS_RED_ZONE, -16(%rsp)
	movq FAULT_FORMS_RBX(%r15), %rbx
	movq FAULT_FORMS_RDX(%r15), %rdx
	movq FAULT_FORMS_R9(%r15), %r9
	pushq FAULT_FORMS_FLAGS(%r15)
	popfq
	/* The push wrote -8(%rsp), not -16(%rsp). */
	jmp *access(%rip)
	.globl fault_forms_done
fault_forms_done:
	movq %rax, fault_forms_out+FAULT_FORMS_RAX(%rip)
	movq %rbx, fault_forms_out+FAULT_FORMS_RBX(%rip)
	movq %rcx, fault_forms_out+FAULT_FORMS_RCX(%rip)
	movq %rdx, fault_forms_out+FAULT_FORMS_RDX(%rip)
	movq %r8, fault_forms_out+FAULT_FORMS_R8(%rip)
	movq %r9, fault_forms_out+FAULT_FORMS_R9(%rip)
	movq -16(%rsp), %rax
	movq %rax, fault_forms_out+FAULT_FORMS_STACK(%rip)
	pushfq
	popq fault_forms_out+FAULT_FORMS_FLAGS(%rip)
	movups %xmm9, fault_forms_out+FAULT_FORMS_XMM9(%rip)
	cmpl $0, fault_forms_avx(%rip)
	je 1f
	vmovdqu %ymm0, fault_forms_out+FAULT_FORMS_YMM0(%rip)
	vmovdqu %ymm1, fault_forms_out+FAULT_FORMS_YMM1(%rip)
	vzeroupper
	jmp 2f
1:	movups %xmm0, fault_forms_out+FAULT_FORMS_YMM0(%rip)
	movups %xmm1, fault_forms_out+FAULT_FORMS_YMM1(%rip)
2:	movq $1, fault_forms_out+FAULT_FORMS_DONE(%rip)
	cmpl $0, wrong_path(%rip)
	jne restore_checkpoint_ROB_LEN
.Lreturn:
	addq $8, %rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rbp
	popq %rbx
	ret
	.size fault_forms_run, .-fault_forms_run
	.local wrong_path, access
	.comm wrong_path, 4, 4
	.comm access, 8, 8
	.section .note.GNU-stack, "", @progbits
