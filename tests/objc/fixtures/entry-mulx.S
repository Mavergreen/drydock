/* Fixture: mulx reads rdx implicitly and its r/m operand, and nothing else; its two other registers
 * are written. Never executed.
 *
 *   _mulx_other  r15 holds objc_msgSend; mulx reads rbx and rdx: not a read of the entry point
 *   _mulx_rm     r15 holds objc_msgSend and is mulx's r/m operand: refused
 *   _mulx_pp66   the same VEX map-2 F6 with pp=66, not mulx (by bytes, vex.pp 1): reads every register, so r15 is refused
 *   _mulx_rdx    rdx holds objc_msgSend, which mulx reads implicitly: refused
 */
	.text
	.globl _main
	.p2align 4
_main:
	pushq %rbp
	movq %rsp, %rbp
	callq _mulx_other
	callq _mulx_rm
	callq _mulx_pp66
	callq _mulx_rdx
	xorl %eax, %eax
	popq %rbp
	retq

	.p2align 4
_mulx_other:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	mulxq %rbx, %rax, %rcx
	xorl %r15d, %r15d
	retq

	.p2align 4
_mulx_rm:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	mulxq %r15, %rax, %rcx
	xorl %r15d, %r15d
	retq

	.p2align 4
_mulx_pp66:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	.byte 0xc4, 0xe2, 0xf9, 0xf6, 0xc8
	xorl %r15d, %r15d
	retq

	.p2align 4
_mulx_rdx:
	movq _objc_msgSend@GOTPCREL(%rip), %rdx
	mulxq %rbx, %rax, %rcx
	xorl %edx, %edx
	retq
