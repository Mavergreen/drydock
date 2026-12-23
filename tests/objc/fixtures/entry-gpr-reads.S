/* Fixture: each function loads objc_msgSend from its GOT slot into r15 and then reads r15 with one
 * instruction that is not a call through it. Every one is cannot-measure: "objc entry point in r15
 * is read other than to call through it". The reading instruction is at function + 7. Never executed.
 *
 *   _adcx_reg  adcx %rax, %r15     (66 0F 38 F6: r15 is its reg operand, read and written)
 *   _adox_rm   adox %r15, %rax     (F3 0F 38 F6: r15 is its rm operand)
 *   _vmovq     vmovq %r15, %xmm0   (VEX map 1, 6E)
 *   _vcvtsi2sd vcvtsi2sd %r15, %xmm0, %xmm0   (VEX map 1, 2A)
 *   _vpinsrw   vpinsrw $0, %r15d, %xmm0, %xmm0   (VEX map 1, C4)
 *   _movbe     movbe %r15, _sink(%rip)   (0F 38 F1: the store form reads its reg operand)
 *   _crc32     crc32b %al, %r15d         (F2 0F 38 F0: the accumulator is read)
 *   _movdiri   movdiri %r15, (%rax)      (0F 38 F9, by bytes: a store of a general-purpose register)
 *   _wruss     wrussq %r15, (%rax)       (66 0F 38 F5, by bytes: likewise)
 */
	.text
	.globl _main
	.p2align 4
_main:
	pushq %rbp
	movq %rsp, %rbp
	callq _adcx_reg
	callq _adox_rm
	callq _vmovq
	callq _vcvtsi2sd
	callq _vpinsrw
	callq _movbe
	callq _crc32
	callq _movdiri
	callq _wruss
	xorl %eax, %eax
	popq %rbp
	retq

	.p2align 4
_adcx_reg:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	adcxq %rax, %r15
	retq

	.p2align 4
_adox_rm:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	adoxq %r15, %rax
	retq

	.p2align 4
_vmovq:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	vmovq %r15, %xmm0
	retq

	.p2align 4
_vcvtsi2sd:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	vcvtsi2sdq %r15, %xmm0, %xmm0
	retq

	.p2align 4
_vpinsrw:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	vpinsrw $0, %r15d, %xmm0, %xmm0
	retq

	.p2align 4
_movbe:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	movbeq %r15, _sink(%rip)
	retq

	.p2align 4
_crc32:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	crc32b %al, %r15d
	retq

	.p2align 4
_movdiri:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	.byte 0x4c, 0x0f, 0x38, 0xf9, 0x38
	retq

	.p2align 4
_wruss:
	movq _objc_msgSend@GOTPCREL(%rip), %r15
	.byte 0x66, 0x4c, 0x0f, 0x38, 0xf5, 0x38
	retq

	.section __DATA,__data
	.p2align 3
_sink:
	.quad 0
