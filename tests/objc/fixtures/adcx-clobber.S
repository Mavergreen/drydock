/* Fixture: adcx writes its reg operand, so a selector held there does not survive it. Never executed.
 *
 *   _plain  a send of `description`: its selector is the selref
 *   _adcx   the same, but `adcxq %rax, %rsi` between the selref load and the send: the selector is unknown
 */
	.section __TEXT,__objc_methname,cstring_literals
L_sel_a:
	.asciz "description"
	.section __DATA,__objc_selrefs,literal_pointers,no_dead_strip
	.p2align 3
L_selref_a:
	.quad L_sel_a
	.section __DATA,__objc_classrefs,regular,no_dead_strip
	.p2align 3
L_classref_NSString:
	.quad _OBJC_CLASS_$_NSString
	.section __DATA,__objc_imageinfo,regular,no_dead_strip
	.long 0
	.long 0
	.text
	.globl _main
	.p2align 4
_main:
	pushq %rbp
	movq %rsp, %rbp
	callq _plain
	callq _adcx
	xorl %eax, %eax
	popq %rbp
	retq
	.p2align 4
_plain:
	pushq %rbp
	movq %rsp, %rbp
	movq L_classref_NSString(%rip), %rdi
	movq L_selref_a(%rip), %rsi
	callq _objc_msgSend
	popq %rbp
	retq
	.p2align 4
_adcx:
	pushq %rbp
	movq %rsp, %rbp
	movq L_classref_NSString(%rip), %rdi
	movq L_selref_a(%rip), %rsi
	adcxq %rax, %rsi
	callq _objc_msgSend
	popq %rbp
	retq
