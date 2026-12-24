/* Fixture: an NS*FromString import absent from src/objc/macho-reader.c ROLES stays refused,
 * unclassified-objc-runtime-import. NSWidgetFromString is not a real function; linked with -U, the
 * reader knows it only by its name. Hand-assembled. Never executed. */
	.text
	.globl _main
	.p2align 4
_main:
	pushq %rbp
	movq %rsp, %rbp
	xorl %edi, %edi
	callq *_NSWidgetFromString@GOTPCREL(%rip)
	xorl %eax, %eax
	popq %rbp
	retq
