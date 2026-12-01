/* In MAKE_CHECKPOINT: rax/rbx are already saved. Keep the other temporaries
 * on the runtime stack, including on a refused checkpoint. No application
 * store, instrumentation, or C call occurs in this decision.
 * Density j (teapot_nested_density) takes 2^j samples per doubling [2^k, 2^(k+1)):
 * a root mispredicts when the low max(k-j, 0) bits of its count are zero; a
 * nested visit is allowed on every visit while k <= j, else once per sub-bucket
 * of 2^(k-j) visits at a hashed position. j = 0 is the power-of-two schedule. */
	movq checkpoint_cnt, %rax
	cmpq $MAX_CHECKPOINTS, %rax
	jge .Lskip_checkpoint\@
	pushq %rcx
	pushq %rdx
	pushq %rsi
	movq checkpoint_target_metadata+CHECKPOINT_TARGET_BRANCH_COUNTER_ADDR, %rbx
	movzbl checkpoint_target_metadata+CHECKPOINT_TARGET_OUTCOME, %ecx
	leaq (%rbx,%rcx,2), %rsi
	testq %rax, %rax
	jnz .Lhashed_tree\@
	movzwl (%rsi), %edx
	cmpl $0xffff, %edx
	je .Lhashed_skip\@
	incl %edx
	movw %dx, (%rsi)
	leal -1(%rdx), %ecx
	testl %edx, %ecx
	jz .Lhashed_root\@
	movl teapot_nested_density, %eax
	testl %eax, %eax
	jz .Lhashed_skip\@
	bsrl %edx, %ecx
	subl %eax, %ecx
	jle .Lhashed_root\@
	movl $1, %eax
	shll %cl, %eax
	decl %eax
	testl %eax, %edx
	jnz .Lhashed_skip\@
.Lhashed_root\@:
	incl teapot_nested_root_gen
	jnz .Lhashed_allow\@
	incl teapot_nested_root_gen
	jmp .Lhashed_allow\@
.Lhashed_tree\@:
	movl teapot_nested_root_gen, %eax
	cmpl %eax, 4(%rbx)
	je .Lhashed_generation_ready\@
	movl %eax, 4(%rbx)
	movl $0, 8(%rbx)
.Lhashed_generation_ready\@:
	movzwl 8(%rsi), %edx
	cmpl $0xffff, %edx
	je .Lhashed_skip\@
	incl %edx
	movw %dx, 8(%rsi)
	cmpl $1, %edx
	je .Lhashed_allow\@
	cmpl $0xffff, %edx
	je .Lhashed_skip\@
	/* key = (u64(root_gen) << 24) ^ (site_index << 1) ^ outcome */
	shlq $24, %rax
	movq checkpoint_target_metadata+CHECKPOINT_TARGET_SITE_INDEX, %rsi
	shlq $1, %rsi
	xorq %rax, %rsi
	xorq %rcx, %rsi
	xorq teapot_nested_seed_word, %rsi
	movabsq $0xbf58476d1ce4e5b9, %rbx
	imulq %rbx, %rsi
	movq %rsi, %rax
	shrq $31, %rax
	xorq %rax, %rsi
	bsrl %edx, %ecx
	movabsq $0x94d049bb133111eb, %rax
	imulq %rcx, %rax
	addq %rax, %rsi
	movl $1, %eax
	shll %cl, %eax
	subl %eax, %edx
	subl teapot_nested_density, %ecx
	jle .Lhashed_allow\@
	/* edx = offset in the octave, ecx = k - j. Sub-bucket b = edx >> ecx
	 * adds b * C3 to the hash, so b = 0 (always so for j = 0) leaves it unchanged. */
	movl %edx, %eax
	shrl %cl, %eax
	movabsq $0xd1b54a32d192ed03, %rbx
	imulq %rbx, %rax
	addq %rax, %rsi
	movq %rsi, %rax
	shrq $29, %rax
	xorq %rax, %rsi
	movabsq $0xbf58476d1ce4e5b9, %rbx
	imulq %rbx, %rsi
	movq %rsi, %rax
	shrq $32, %rax
	xorq %rax, %rsi
	movl $1, %eax
	shll %cl, %eax
	decl %eax
	andl %eax, %edx
	andl %esi, %eax
	cmpl %edx, %eax
	jne .Lhashed_skip\@
.Lhashed_allow\@:
	popq %rsi
	popq %rdx
	popq %rcx
	movq checkpoint_cnt, %rax
	jmp .Lhashed_done\@
.Lhashed_skip\@:
	popq %rsi
	popq %rdx
	popq %rcx
	jmp .Lskip_checkpoint\@
.Lhashed_done\@:
