/* Fixture: objc_msgSend's GOT entry point in an argument register at a conditional tail call, against its jmp
 * control. Hand-assembled; never executed.
 *   FORM 0  the entry point in rdi at `jne _free`: it is passed as an argument: cannot-measure
 *   FORM 1  as 0 by jmp
 *   FORM 2  a copy in rdx at `jne _objc_msgSend` sending +[NSWindow string], which takes no parameter: measured
 *   FORM 3  as 2 by jmp */
	.section __DATA,__objc_classrefs,regular,no_dead_strip
	.p2align 3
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
	.globl _entry_tail
	.p2align 4
_entry_tail:
#if FORM <= 1
	movq	_objc_msgSend@GOTPCREL(%rip), %rdi
#if FORM == 0
	testq	%rsi, %rsi
	jne	_free
#else
	jmp	_free
#endif
#else
	movq	_objc_msgSend@GOTPCREL(%rip), %rdx
	movq	L_cls_NSWindow(%rip), %rdi
	movq	L_sel_string(%rip), %rsi
#if FORM == 2
	testq	%rcx, %rcx
	jne	_objc_msgSend
#else
	jmp	_objc_msgSend
#endif
	xorl	%edx, %edx
#endif
	retq
