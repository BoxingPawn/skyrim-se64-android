/* Native x86-64 runner for the synthetic --inline-leaves fixture (ntinline1). HOST only.
 * void nt_inline_native64(const void *entry, uint64_t io[18]);
 *   io[0..15] = guest rax..r15 in SeCpu order (io[4] = guest rsp, whose slot holds the
 *   address of nt_inline_back64), io[16] = rflags in (arithmetic bits) / out.
 * Loads every GPR, switches to the guest stack and JUMPS to entry; the guest's final ret
 * lands on nt_inline_back64, which stores every GPR (rsp too) and rflags back into io. */
	.text
	.globl nt_inline_native64
	.globl nt_inline_back64
	.type nt_inline_native64, @function
nt_inline_native64:
	pushq %rbx; pushq %rbp; pushq %r12; pushq %r13; pushq %r14; pushq %r15
	movq %rdi, g_entry(%rip)
	movq %rsi, g_io(%rip)
	movq %rsp, g_host_rsp(%rip)
	pushq 128(%rsi)
	popfq
	movq %rsi, %rax
	movq 8(%rax), %rcx
	movq 16(%rax), %rdx
	movq 24(%rax), %rbx
	movq 40(%rax), %rbp
	movq 48(%rax), %rsi
	movq 56(%rax), %rdi
	movq 64(%rax), %r8
	movq 72(%rax), %r9
	movq 80(%rax), %r10
	movq 88(%rax), %r11
	movq 96(%rax), %r12
	movq 104(%rax), %r13
	movq 112(%rax), %r14
	movq 120(%rax), %r15
	movq 32(%rax), %rsp
	movq 0(%rax), %rax
	jmp *g_entry(%rip)
nt_inline_back64:
	movq %rax, g_tmp(%rip)
	movq %rsp, g_tmp2(%rip)
	movq g_host_rsp(%rip), %rsp
	pushfq
	movq g_io(%rip), %rax
	popq 128(%rax)
	movq %rcx, 8(%rax)
	movq %rdx, 16(%rax)
	movq %rbx, 24(%rax)
	movq %rbp, 40(%rax)
	movq %rsi, 48(%rax)
	movq %rdi, 56(%rax)
	movq %r8, 64(%rax)
	movq %r9, 72(%rax)
	movq %r10, 80(%rax)
	movq %r11, 88(%rax)
	movq %r12, 96(%rax)
	movq %r13, 104(%rax)
	movq %r14, 112(%rax)
	movq %r15, 120(%rax)
	movq g_tmp2(%rip), %rcx
	movq %rcx, 32(%rax)
	movq g_tmp(%rip), %rcx
	movq %rcx, 0(%rax)
	popq %r15; popq %r14; popq %r13; popq %r12; popq %rbp; popq %rbx
	ret
	.size nt_inline_native64, .-nt_inline_native64
	.bss
	.align 8
g_entry: .quad 0
g_io: .quad 0
g_host_rsp: .quad 0
g_tmp: .quad 0
g_tmp2: .quad 0
	.section .note.GNU-stack,"",@progbits
