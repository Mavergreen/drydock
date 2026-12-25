/* Fixture: a transfer from _site to a target the reader knows by symbol or by --bridge-root, inside the same function
 * when the binary has no LC_FUNCTION_STARTS or its starts omit the target. Hand-assembled; never executed.
 *   TGT 0  objc2's CachedSel::fetch: a jump to it is unrecognized-fetch-site
 *   TGT 1  objc2's Sel::register_unchecked, given a parameter: computed-selector-producer
 *   TGT 2  _fixture_bridge, named as a bridge root: a bridge-call row
 *   XFER 0 jne, XFER 1 jmp (the control) */
#define FETCH __RNvMNtNtCs2WYrep5oUp8_5objc215___macro_helpers5cacheNtB2_9CachedSel5fetch
#define REGISTER __RNvMs2_NtCs2ucXwfqiSr7_5objc27runtimeNtB5_3Sel18register_unchecked
#if TGT == 0
#define TARGET FETCH
#elif TGT == 1
#define TARGET REGISTER
#else
#define TARGET _fixture_bridge
#endif
	.text
	.globl _site
	.p2align 4
_site:
	pushq	%rbp
	movq	%rsp, %rbp
	testq	%rsi, %rsi
	popq	%rbp
#if XFER == 0
	jne	TARGET
#else
	jmp	TARGET
#endif
	xorl	%eax, %eax
	retq
	.globl TARGET
	.p2align 4
TARGET:
	xorl	%eax, %eax
	retq
	.globl _main
	.p2align 4
_main:
	xorl	%eax, %eax
	retq
