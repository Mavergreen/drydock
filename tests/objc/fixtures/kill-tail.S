/* Fixture: a selector kept in a frame slot that a callee given the frame's address may reach, then reloaded for a
 * send. Hand-assembled; never executed.
 *   FORM 0  between store and reload, a conditional tail call: its callee never returns here, so the fallthrough
 *           keeps the slot and the send's selector is string
 *   FORM 1  the same with a call (the control): the callee may write the slot, so the selector is unknown */
	.section __DATA,__objc_classrefs,regular,no_dead_strip
	.p2align 3
L_cls_NSString:
	.quad _OBJC_CLASS_$_NSString
	.section __TEXT,__objc_methname,cstring_literals
L_name_string:
	.asciz "string"
	.section __DATA,__objc_selrefs,literal_pointers,no_dead_strip
	.p2align 3
L_sel_string:
	.quad L_name_string
	.section __DATA,__objc_imageinfo,regular,no_dead_strip
	.long 0
	.long 64
	.text
	.globl _main
	.p2align 4
_main:
	xorl	%eax, %eax
	retq
	.globl _kill_tail
	.p2align 4
_kill_tail:
	pushq	%rbp
	movq	%rsp, %rbp
	pushq	%rbx
	subq	$40, %rsp
	movq	%rdi, %rbx
	leaq	-48(%rbp), %rdi
	callq	_free
	movq	L_sel_string(%rip), %rax
	movq	%rax, -16(%rbp)
#if FORM == 0
	testq	%rbx, %rbx
	jne	_free
#else
	leaq	-48(%rbp), %rdi
	callq	_free
#endif
	movq	L_cls_NSString(%rip), %rdi
	movq	-16(%rbp), %rsi
	callq	_objc_msgSend
	addq	$40, %rsp
	popq	%rbx
	popq	%rbp
	retq
