/* Native x86-64 execution trampoline for the synthetic NT leaf fixture (R21 ntleaf1).
 * void nt_leaf_native64(const void *code, uint64_t io[8]);
 *   io[0]=rsi  io[1]=rdi  io[2]=rcx  io[3]=rdx  io[7]=rax   (inputs)
 *   io[4]=rax  io[5]=rcx  io[6]=rdx                    (outputs)
 * The synthetic fixture code only touches rax/rcx/rdx/rsi/rdi, so rbx survives as the
 * io pointer. Executing the fixture's real bytes is the oracle for both the "native"
 * way and the Tier-0 dispatch stub of nt_leaf_harness64.c. HOST x86-64 only. */
	.text
	.globl nt_leaf_native64
	.type nt_leaf_native64, @function
nt_leaf_native64:
	pushq	%rbx
	movq	%rsi, %rbx          /* io */
	movq	%rdi, %r10          /* code */
	movq	0(%rbx), %rsi
	movq	8(%rbx), %rdi
	movq	16(%rbx), %rcx
	movq	24(%rbx), %rdx
	movq	56(%rbx), %rax
	call	*%r10
	movq	%rax, 32(%rbx)
	movq	%rcx, 40(%rbx)
	movq	%rdx, 48(%rbx)
	popq	%rbx
	ret
	.size nt_leaf_native64, .-nt_leaf_native64
	.section .note.GNU-stack,"",@progbits
