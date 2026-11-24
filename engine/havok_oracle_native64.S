/* Contained x86 reference trampoline. Native guest addresses are mapped only
 * inside the disposable oracle process, never the portable game runtime. */
.text
.globl havok_native_enter
.type havok_native_enter,@function
havok_native_enter:
 push %rbp
 push %rbx
 push %r12
 push %r13
 push %r14
 push %r15
 mov %rsp,havok_host_rsp(%rip)
 stmxcsr havok_host_mx(%rip)
 ldmxcsr havok_native_state+400(%rip)
 pushq havok_native_state+392(%rip)
 popfq
 movdqu havok_native_state+128(%rip),%xmm0
 movdqu havok_native_state+144(%rip),%xmm1
 movdqu havok_native_state+160(%rip),%xmm2
 movdqu havok_native_state+176(%rip),%xmm3
 movdqu havok_native_state+192(%rip),%xmm4
 movdqu havok_native_state+208(%rip),%xmm5
 movdqu havok_native_state+224(%rip),%xmm6
 movdqu havok_native_state+240(%rip),%xmm7
 movdqu havok_native_state+256(%rip),%xmm8
 movdqu havok_native_state+272(%rip),%xmm9
 movdqu havok_native_state+288(%rip),%xmm10
 movdqu havok_native_state+304(%rip),%xmm11
 movdqu havok_native_state+320(%rip),%xmm12
 movdqu havok_native_state+336(%rip),%xmm13
 movdqu havok_native_state+352(%rip),%xmm14
 movdqu havok_native_state+368(%rip),%xmm15
 mov havok_native_state+0(%rip),%rax
 mov havok_native_state+8(%rip),%rcx
 mov havok_native_state+16(%rip),%rdx
 mov havok_native_state+24(%rip),%rbx
 mov havok_native_state+40(%rip),%rbp
 mov havok_native_state+48(%rip),%rsi
 mov havok_native_state+56(%rip),%rdi
 mov havok_native_state+64(%rip),%r8
 mov havok_native_state+72(%rip),%r9
 mov havok_native_state+80(%rip),%r10
 mov havok_native_state+88(%rip),%r11
 mov havok_native_state+96(%rip),%r12
 mov havok_native_state+104(%rip),%r13
 mov havok_native_state+112(%rip),%r14
 mov havok_native_state+120(%rip),%r15
 mov havok_native_state+32(%rip),%rsp
 jmp *havok_native_target(%rip)
.globl havok_native_capture
havok_native_capture:
 mov %rax,havok_native_state+0(%rip)
 mov %rcx,havok_native_state+8(%rip)
 mov %rdx,havok_native_state+16(%rip)
 mov %rbx,havok_native_state+24(%rip)
 mov %rsp,havok_native_state+32(%rip)
 mov %rbp,havok_native_state+40(%rip)
 mov %rsi,havok_native_state+48(%rip)
 mov %rdi,havok_native_state+56(%rip)
 mov %r8,havok_native_state+64(%rip)
 mov %r9,havok_native_state+72(%rip)
 mov %r10,havok_native_state+80(%rip)
 mov %r11,havok_native_state+88(%rip)
 mov %r12,havok_native_state+96(%rip)
 mov %r13,havok_native_state+104(%rip)
 mov %r14,havok_native_state+112(%rip)
 mov %r15,havok_native_state+120(%rip)
 mov havok_host_rsp(%rip),%rsp
 pushfq
 popq havok_native_state+392(%rip)
 stmxcsr havok_native_state+400(%rip)
 movdqu %xmm0,havok_native_state+128(%rip)
 movdqu %xmm1,havok_native_state+144(%rip)
 movdqu %xmm2,havok_native_state+160(%rip)
 movdqu %xmm3,havok_native_state+176(%rip)
 movdqu %xmm4,havok_native_state+192(%rip)
 movdqu %xmm5,havok_native_state+208(%rip)
 movdqu %xmm6,havok_native_state+224(%rip)
 movdqu %xmm7,havok_native_state+240(%rip)
 movdqu %xmm8,havok_native_state+256(%rip)
 movdqu %xmm9,havok_native_state+272(%rip)
 movdqu %xmm10,havok_native_state+288(%rip)
 movdqu %xmm11,havok_native_state+304(%rip)
 movdqu %xmm12,havok_native_state+320(%rip)
 movdqu %xmm13,havok_native_state+336(%rip)
 movdqu %xmm14,havok_native_state+352(%rip)
 movdqu %xmm15,havok_native_state+368(%rip)
 ldmxcsr havok_host_mx(%rip)
 cld
 pop %r15
 pop %r14
 pop %r13
 pop %r12
 pop %rbx
 pop %rbp
 ret
.section .note.GNU-stack,"",@progbits
.text
.globl havok_import_gct
.type havok_import_gct,@function
havok_import_gct:
 movl havok_import_tid(%rip),%eax
 ret
.globl havok_import_acosf
.type havok_import_acosf,@function
/* Win64 guest-visible effect of the runtime acosf import: only XMM0 lane0 (float) and the MXCSR
 * inexact bit change; every GPR, flags, XMM1-15 and upper XMM0 lanes are preserved. */
havok_import_acosf:
 mov %rsp,havok_import_saved_rsp(%rip)
 lea havok_import_stack+8192(%rip),%rsp
 push %rbp
 mov %rsp,%rbp
 pushfq
 push %rax
 push %rcx
 push %rdx
 push %rsi
 push %rdi
 push %r8
 push %r9
 push %r10
 push %r11
 sub $320,%rsp
 and $-16,%rsp
 movdqu %xmm0,0(%rsp)
 movdqu %xmm1,16(%rsp)
 movdqu %xmm2,32(%rsp)
 movdqu %xmm3,48(%rsp)
 movdqu %xmm4,64(%rsp)
 movdqu %xmm5,80(%rsp)
 movdqu %xmm6,96(%rsp)
 movdqu %xmm7,112(%rsp)
 movdqu %xmm8,128(%rsp)
 movdqu %xmm9,144(%rsp)
 movdqu %xmm10,160(%rsp)
 movdqu %xmm11,176(%rsp)
 movdqu %xmm12,192(%rsp)
 movdqu %xmm13,208(%rsp)
 movdqu %xmm14,224(%rsp)
 movdqu %xmm15,240(%rsp)
 stmxcsr 256(%rsp)
 movl $0x1f80,260(%rsp)
 ldmxcsr 260(%rsp)
 call acosf@PLT
 stmxcsr 264(%rsp)
 movd %xmm0,268(%rsp)
 movdqu 0(%rsp),%xmm0
 movdqu 16(%rsp),%xmm1
 movdqu 32(%rsp),%xmm2
 movdqu 48(%rsp),%xmm3
 movdqu 64(%rsp),%xmm4
 movdqu 80(%rsp),%xmm5
 movdqu 96(%rsp),%xmm6
 movdqu 112(%rsp),%xmm7
 movdqu 128(%rsp),%xmm8
 movdqu 144(%rsp),%xmm9
 movdqu 160(%rsp),%xmm10
 movdqu 176(%rsp),%xmm11
 movdqu 192(%rsp),%xmm12
 movdqu 208(%rsp),%xmm13
 movdqu 224(%rsp),%xmm14
 movdqu 240(%rsp),%xmm15
 movl 268(%rsp),%eax
 pinsrd $0,%eax,%xmm0
 movl 264(%rsp),%eax
 andl $0x20,%eax
 orl 256(%rsp),%eax
 movl %eax,260(%rsp)
 ldmxcsr 260(%rsp)
 lea -80(%rbp),%rsp
 pop %r11
 pop %r10
 pop %r9
 pop %r8
 pop %rdi
 pop %rsi
 pop %rdx
 pop %rcx
 pop %rax
 popfq
 pop %rbp
 mov havok_import_saved_rsp(%rip),%rsp
 ret
.data
.local havok_import_stack
.comm havok_import_stack,8192,16
.local havok_import_saved_rsp
.comm havok_import_saved_rsp,8,8
.globl havok_import_tid
havok_import_tid: .long 0
