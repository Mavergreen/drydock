/* Fixture: one send whose receiver, rbx, is +NSString on the straight path and +NSWindow on the edge
 * under test, so both must reach the send. Hand-assembled; never executed.
 *   FORM 0  jne back edge (the control for 1-4)
 *   FORM 1  loop back edge
 *   FORM 2  loope back edge
 *   FORM 3  loopne back edge
 *   FORM 4  jrcxz back edge
 *   FORM 5  xbegin's abort edge, xend on the straight path after NSString
 *   FORM 6  jne forward edge (the control for 5 and 7)
 *   FORM 7  xbegin's abort edge, xbegin and xend both before NSString
 *   FORM 8  the receiver in rax: NSWindow before an xbegin whose abort edge writes rax, so it stays unknown
 *   FORM 9  NSWindow, then a send that only xbegin's abort edge reaches: it starts from that edge, not unknown */
	.section __DATA,__objc_classrefs,regular,no_dead_strip
	.p2align 3
L_cls_NSString:
	.quad _OBJC_CLASS_$_NSString
L_cls_NSWindow:
	.quad _OBJC_CLASS_$_NSWindow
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

	.globl _edges
	.p2align 4
_edges:
	pushq	%rbp
	movq	%rsp, %rbp
	pushq	%rbx
	pushq	%r12
#if FORM <= 4
	movq	L_cls_NSString(%rip), %rbx
	movl	$3, %r12d
L_top:
	movq	%rbx, %rdi
	movq	L_sel_string(%rip), %rsi
	callq	*_objc_msgSend@GOTPCREL(%rip)
	movq	L_cls_NSWindow(%rip), %rbx
	movl	%r12d, %ecx
	decl	%r12d
#if FORM == 0
	testl	%ecx, %ecx
	jne	L_top
#elif FORM == 1
	loop	L_top
#elif FORM == 2
	loope	L_top
#elif FORM == 3
	loopne	L_top
#else
	jrcxz	L_top
#endif
#elif FORM == 8
	movq	L_cls_NSWindow(%rip), %rax
	xbegin	L_send8
	xend
L_send8:
	movq	%rax, %rdi
	movq	L_sel_string(%rip), %rsi
	callq	*_objc_msgSend@GOTPCREL(%rip)
#elif FORM == 9
	movq	L_cls_NSWindow(%rip), %rbx
	xbegin	L_abort9
	xend
	jmp	L_out9
L_abort9:
	movq	%rbx, %rdi
	movq	L_sel_string(%rip), %rsi
	callq	*_objc_msgSend@GOTPCREL(%rip)
L_out9:
#else
	movq	L_cls_NSWindow(%rip), %rbx
#if FORM == 5
	xbegin	L_send
	movq	L_cls_NSString(%rip), %rbx
	xend
#elif FORM == 6
	testq	%rdi, %rdi
	jne	L_send
	movq	L_cls_NSString(%rip), %rbx
#else
	xbegin	L_send
	xend
	movq	L_cls_NSString(%rip), %rbx
#endif
L_send:
	movq	%rbx, %rdi
	movq	L_sel_string(%rip), %rsi
	callq	*_objc_msgSend@GOTPCREL(%rip)
#endif
	popq	%r12
	popq	%rbx
	popq	%rbp
	retq
