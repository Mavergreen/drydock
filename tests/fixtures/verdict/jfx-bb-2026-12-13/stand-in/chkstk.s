# platform: macOS 10.9 x86_64 -- ___chkstk_darwin: probe each page of a stack allocation of %rax bytes,
# preserving every register (the contract clang's callers rely on).
	.text
	.globl ____chkstk_darwin
____chkstk_darwin:
	pushq %rcx
	pushq %rax
	cmpq $0x1000, %rax
	leaq 24(%rsp), %rcx
	jb 2f
1:	subq $0x1000, %rcx
	orq $0, (%rcx)
	subq $0x1000, %rax
	cmpq $0x1000, %rax
	ja 1b
2:	subq %rax, %rcx
	orq $0, (%rcx)
	popq %rax
	popq %rcx
	retq
