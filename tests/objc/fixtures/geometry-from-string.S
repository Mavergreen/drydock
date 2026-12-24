/* Fixture: NSPointFromString, NSRectFromString, NSSizeFromString and NSRangeFromString are plain C
 * functions (they parse a struct out of an NSString), so importing them is not an unclassified
 * objc runtime import. Hand-assembled so no SDK declaration is needed. Never executed. */
	.text
	.globl _main
	.p2align 4
_main:
	pushq %rbp
	movq %rsp, %rbp
	xorl %edi, %edi
	callq *_NSPointFromString@GOTPCREL(%rip)
	xorl %edi, %edi
	callq *_NSRectFromString@GOTPCREL(%rip)
	xorl %edi, %edi
	callq *_NSSizeFromString@GOTPCREL(%rip)
	xorl %edi, %edi
	callq *_NSRangeFromString@GOTPCREL(%rip)
	xorl %eax, %eax
	popq %rbp
	retq
