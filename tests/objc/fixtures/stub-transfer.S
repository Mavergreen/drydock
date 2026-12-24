/* Fixture: a transfer to an import stub at _site+0x11, the last instruction of __text but its ret, so __stubs follows within
 * rel8 reach. The test patches the jne rel32 build into the other forms of that transfer. Hand-assembled; never
 * executed.
 *   TARGET 1  method_exchangeImplementations (a swizzle)
 *   TARGET 2  objc_msgSend, +[NSWindow string]
 *   TARGET 3  class_addMethod (a registration)
 *   XFER 0    call; 1 jmp; 2 jne rel32 (0F 85) */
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
#if TARGET == 1
#define STUB _method_exchangeImplementations
#elif TARGET == 2
#define STUB _objc_msgSend
#else
#define STUB _class_addMethod
#endif
	.text
	.globl _main
	.p2align 4
_main:
	xorl	%eax, %eax
	retq
	.globl _site
	.p2align 4
_site:
	movq	L_cls_NSWindow(%rip), %rdi
	movq	L_sel_string(%rip), %rsi
	testq	%rdx, %rdx
#if XFER == 0
	callq	STUB
#elif XFER == 1
	jmp	STUB
#else
	jne	STUB
#endif
	retq
