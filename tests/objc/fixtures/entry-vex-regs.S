/* Fixture: a VEX instruction's memory base is named by VEX.B, as a REX.B would name it. Never executed.
 *
 *   _base_r15  r15 holds objc_msgSend and is the base of a vmovdqu load: refused
 *   _base_rdi  rdi holds objc_msgSend, and r15 (not rdi) is the base: not a read of the entry point
 *   _index_r15 r15 holds objc_msgSend and is the index of a vmovdqu load (VEX.X): refused
 *
 * The load is at function + 7. */
	.text
	.globl _main
	.p2align 4
_main:
	pushq %rbp
	movq %rsp, %rbp
	callq _base_r15
	callq _base_rdi
	callq _index_r15
	xorl %eax, %eax
	popq %rbp
	retq

	.p2align 4
_base_r15:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	vmovdqu (%r15), %xmm0
	xorl %r15d, %r15d
	retq

	.p2align 4
_base_rdi:
	movq _objc_msgSend@GOTPCREL(%rip), %rdi
	vmovdqu (%r15), %xmm0
	xorl %edi, %edi
	retq

	.p2align 4
_index_r15:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	vmovdqu (%rax,%r15), %xmm0
	xorl %r15d, %r15d
	retq
