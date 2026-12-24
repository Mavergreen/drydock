/* Fixture: _tail_f reads a table placed after its ret (aws-lc's precomputed tables are laid out so), and the table's
 * bytes name ROOT, an explored function, twice: a jmp rel32 the reader decodes, then, past a byte that does not decode,
 * a 4-byte window the undecodable sweep reads as a rel32 (a load's disp32, which the reader never decodes). Built into tests/objc/fixtures/table-consumer.m's link, ROOT
 * is table-provider.m's activation root; with TAIL_STANDALONE, alone, ROOT is _tail_root. Each TAIL_ switch opens one
 * way into the table, which then stays code (tests/objc/objc-tail-test.sh). Never executed.
 *
 *   FALLTHROUGH  no ret: the prefix runs into the table      JMP_REG     jmp *%rax before the ret, case code after it
 *   LSDA         _tail_f has an LSDA                         LEA_OTHER   another function takes the table's address
 *   LEA_OWN      _tail_f takes it by lea, not a load         JTABLE      the relative jump-table idiom into the table
 *   JCC_AFTER    a jcc to a block after the ret              CALL_AFTER  a call to that block
 *   XBEGIN       an xbegin whose abort block, after the ret, calls method_setImplementation
 *   HIDDEN       another function's undecodable bytes may encode a rel32 into the table
 *   REBASE       a rebased pointer into the table            FSTART      _tail_mid, a function start in the table
 *   SYM=VA       a local absolute symbol at VA               EXP=VA      a global one, which is exported
 *   DESYNC       a jmp into the middle of _tail_f's load     DICE        data in code in the prefix
 *   PAD          another function's LSDA lands in the table  SWIFT       a __swift5_types relative pointer to it
 *   LPSTART      with PAD, that LSDA has an lpStart
 *   IMP          a relative method list's IMP is the table
 *   PERSONALITY  _tail_p's CIE, whose personality the test re-points into the table (lld writes only indirect ones)
 *   FDE          with PAD, _tail_g is DWARF-only (its CFA is rbx), so its LSDA is its FDE's
 *   LEA_TABLE    _tail_f reads the table as aws-lc's edwards25519_scalarmulbase does: its lea'd address spilled to a
 *                slot, reloaded in a loop a forward jmp enters and a backward jne closes, advanced by add $imm, and
 *                read through while mulx, adcx and adox run; then every way to let go of it that leaves no address
 *   T_*          _tail_f lea's its own range and lets it out one way each (tests/objc/objc-tail-test.sh names each)
 *   TAIL_TAINT   with LEA_TABLE or a T_ case: _tail_global, which they store to
 *
 * And beside _tail_f, standalone only:
 *   CYCLE        _tail_a's and _tail_b's tails each hold a window into the other's, and nothing else reaches them
 *   CHAIN        _tail_c's tail, reached by a rebased pointer, jmps into _tail_d's (which jmps into _tail_e's), then
 *                into _tail_w's; _tail_u's, reached so too, holds a window into _tail_v's, then one into _tail_x's
 *   JMP_OVER     _tail_j jmps over its table to the code after it
 *   DUP          _tail_dup, which lea's its table and returns it, as tests/objc/fixtures/tail-dup.S's _tail_dup does
 *   XCHAIN       _tail_xa lea's its table, whose window alone keeps _tail_xf's tail, whose window keeps _tail_xb's;
 *                _tail_xc's, reached by a rebased pointer, holds the window into _tail_xd's, which lea's its own;
 *                _tail_xe's table no lea takes
 *
 * And in _tail_f's prefix:
 *   INNER        with LEA_OWN, a local _tail_f_inner after the lea (the test drops its function start)
 */
#ifdef TAIL_STANDALONE
#define ROOT _tail_root
/* jmp rel32 to ROOT + 4: a local ROOT would be reached by a jmp rel8, an external one may not be subtracted. */
#define JMP_ROOT .byte 0xe9; .long ROOT + 4 - (. + 4)
	.text
	.globl _main
	.p2align 4
_main:
	xorl %eax, %eax
	retq
	.p2align 4
_tail_root:
	.cfi_startproc
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	popq %rbp
	retq
	.cfi_endproc
	.p2align 4
_tail_empty:            /* its ret ends where _tail_empty_next starts: an empty tail, so no candidate */
	movq %rdi, %rax
	retq
_tail_empty_next:
	retq
	.p2align 4
_tail_open:             /* falls into bytes that do not decode: no terminator, so no candidate */
	movq %rdi, %rax
	.byte 0x06
	.p2align 4, 0x06        /* not a nop's bytes, whose windows land just past them */
_tail_into:             /* falls into the next function */
	movq %rdi, %rax
_tail_into_next:
	retq
#else
#define ROOT ___fixture_objc_activate_table
#define JMP_ROOT jmp ROOT + 4
	.text
#endif

#ifdef TAIL_PAD
	.p2align 4
_tail_g:
Lg:
	.cfi_startproc
	.cfi_personality 155, ___objc_personality_v0
	.cfi_lsda 16, Lexc_g
#ifdef TAIL_FDE
	.cfi_def_cfa %rbx, 16
#endif
	retq
	.cfi_endproc
#else
	.p2align 4            /* not after _tail_g: .uleb128 takes Lwindow - Lg only within one fragment */
#endif
_tail_f:
#ifdef TAIL_LSDA
	.cfi_startproc
	.cfi_personality 155, ___objc_personality_v0
	.cfi_lsda 16, Lexc_f
#endif
#ifdef TAIL_XBEGIN
	xbegin Lx_abort
#endif
#if defined(TAIL_LEA_OWN)
	leaq Ltable(%rip), %rax
#ifdef TAIL_INNER
_tail_f_inner:
	movq %rax, %rcx
#endif
#elif defined(TAIL_LEA_TABLE)
	endbr64
	pushq %rbx
	pushq %rbp
	subq $0x1e8, %rsp
	movq (%rsp,%rcx,8), %rdx        /* at no constant offset, while no slot holds the table */
	leaq Ltable(%rip), %rax
	movq %rax, 0x1e0(%rsp)
	movq (%rax), %rax
	movl $4, %ecx
	jmp Lt_test
Lt_body:
	movq 0x1e0(%rsp), %rbp
	movq (%rbp), %rdx
	mulxq 8(%rbp), %r8, %r9
	mulxq 0x1d0(%rsp), %r10, %r11
	adcxq %r8, %r10
	adoxq %r9, %r11
	addq $0x60, %rbp
	movq %rbp, 0x1e0(%rsp)
Lt_test:
	decq %rcx
	jne Lt_body
	movq %rbp, %rax
	andq $0xff, %rax
	movq %rax, _tail_global(%rip)
	movq %rbp, %rcx
	andq $0x7f, %rcx
	movq %rcx, _tail_global(%rip)
	movq 0x1e0(%rsp), %rsi
	movq (%rsi), %rsi
	movq 0x1e0(%rsp), %rdi
	xorl %edi, %edi
	movq 0x1e0(%rsp), %r8
	movl $1, %r8d
	movq 0x1e0(%rsp), %r9
	subq %r9, %r9
	movq $0, 0x1e0(%rsp)
	movq 0x1e0(%rsp), %r11
	movq %r11, _tail_global(%rip)
	movq %r10, %rax
	addq $0x1e8, %rsp
	popq %rbp
	popq %rbx
#elif defined(TAIL_T_RDX)
	leaq Ltable(%rip), %rdx
#elif defined(TAIL_T_CALLREG)
	leaq Ltable(%rip), %rcx
	callq *%rcx
	xorl %ecx, %ecx
#elif defined(TAIL_T_GLOBAL)
	leaq Ltable(%rip), %rax
	movq %rax, _tail_global(%rip)
	xorl %eax, %eax
#elif defined(TAIL_T_PUSH)
	leaq Ltable(%rip), %rax
	pushq %rax
	xorl %eax, %eax
#elif defined(TAIL_T_ARG)
	leaq Ltable(%rip), %rdi
	callq _main
	xorl %edi, %edi
#elif defined(TAIL_T_XMM)
	leaq Ltable(%rip), %rax
	movq %rax, %xmm0
	xorl %eax, %eax
	movq %xmm0, _tail_global(%rip)
#elif defined(TAIL_T_SLOT_INDEX)
	leaq Ltable(%rip), %rax
	movq %rax, (%rsp,%rcx)
	xorl %eax, %eax
#elif defined(TAIL_T_RELATIVE)
	leaq Ltable(%rip), %rax
	movslq (%rax,%rdi,4), %rdx
	addq %rax, %rdx
	movq %rdx, _tail_global(%rip)
	xorl %eax, %eax
	xorl %edx, %edx
#elif defined(TAIL_T_ALIAS)
	subq $16, %rsp
	leaq Ltable(%rip), %rax
	movq %rax, 8(%rsp)
	xorl %eax, %eax
	movq %rsp, %rbp
	movq 8(%rbp), %rcx
	movq %rcx, _tail_global(%rip)
	addq $16, %rsp
#elif defined(TAIL_T_ALIAS_LEA)
	subq $16, %rsp
	leaq Ltable(%rip), %rax
	movq %rax, 8(%rsp)
	xorl %eax, %eax
	leaq 8(%rsp), %rcx
	movq (%rcx), %rcx
	movq %rcx, _tail_global(%rip)
	addq $16, %rsp
#elif defined(TAIL_T_ALIAS_XMM)
	subq $16, %rsp
	leaq Ltable(%rip), %rax
	movq %rax, 8(%rsp)
	xorl %eax, %eax
	movq %rsp, %xmm1
	movq %xmm1, %rcx
	movq 8(%rcx), %rcx
	movq %rcx, _tail_global(%rip)
	addq $16, %rsp
#elif defined(TAIL_T_VEC_INDEX)
	leaq Ltable(%rip), %rax
	xorl %eax, %eax
	movdqu %xmm0, (%rsp,%rcx)
#elif defined(TAIL_T_VEC_INDEX_LOAD)
	subq $16, %rsp
	leaq Ltable(%rip), %rax
	movq %rax, 8(%rsp)
	xorl %eax, %eax
	movdqu (%rsp,%rcx), %xmm0
	addq $16, %rsp
#elif defined(TAIL_T_MULX)
	leaq Ltable(%rip), %rax
	mulxq %rax, %r8, %r9
	xorl %eax, %eax
	xorl %r9d, %r9d
	movq %r8, _tail_global(%rip)
#elif defined(TAIL_T_ADX)
	leaq Ltable(%rip), %rax
	xorl %ecx, %ecx
	adoxq %rax, %rcx
	xorl %eax, %eax
	movq %rcx, _tail_global(%rip)
#elif defined(TAIL_T_UNREACHED)
	jmp Lt_unreached_end
Lt_unreached:           /* _tail_enter jumps here; nothing in _tail_f does */
	leaq Ltable(%rip), %rax
	movq %rax, _tail_global(%rip)
	retq
Lt_unreached_end:
	xorl %eax, %eax
#elif defined(TAIL_T_PADDING)
	leaq Ltable(%rip), %rax
#ifdef TAIL_T_ESCAPE
	movq %rax, _tail_global(%rip)   /* the table's address escapes, so only an excuse proves the tail */
#else
	movq (%rax), %rax
#endif
	jmp Lt_padding_end
	nop
	.byte 0x66, 0x90
	nopw 0(%rax,%rax)
	.byte 0x2e, 0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00
	int3
	ud2
Lt_padding_end:
#elif defined(TAIL_T_JOIN)
	leaq Ltable(%rip), %rax
	testq %rdi, %rdi
	jne Lt_join_other
Lt_join:
	movq %rax, _tail_global(%rip)
	xorl %eax, %eax
	xorl %ecx, %ecx
	retq
Lt_join_other:
	xorl %eax, %eax
	leaq Ltable(%rip), %rcx
	jmp Lt_join
#elif defined(TAIL_T_OPAQUE)
	leaq Ltable(%rip), %rax
	popcntq %rax, %rcx
	xorl %eax, %eax
#elif defined(TAIL_T_OPAQUE_SLOT)
	subq $16, %rsp
	leaq Ltable(%rip), %rax
	movq %rax, 8(%rsp)
	xorl %eax, %eax
	movdqu (%rsp), %xmm0
	addq $16, %rsp
#elif defined(TAIL_T_OPAQUE_BASE)
	leaq Ltable(%rip), %rax
	movdqu (%rax), %xmm0
	xorl %eax, %eax
#elif defined(TAIL_T_SLOT_LOAD_INDEX)
	subq $16, %rsp
	leaq Ltable(%rip), %rax
	movq %rax, 8(%rsp)
	xorl %eax, %eax
	movq (%rsp,%rcx,8), %rdx
	addq $16, %rsp
#elif defined(TAIL_T_AND16)
	leaq Ltable(%rip), %rax
	andq $-16, %rax
	movq %rax, _tail_global(%rip)
	xorl %eax, %eax
#elif defined(TAIL_T_CMOV)
	leaq Ltable(%rip), %rax
	xorl %ecx, %ecx
	testq %rdi, %rdi
	cmovneq %rax, %rcx
	xorl %eax, %eax
	movq %rcx, _tail_global(%rip)
#elif defined(TAIL_T_XOR)
	leaq Ltable(%rip), %rax
	movq %rdi, %rcx
	xorq %rax, %rcx
	xorl %eax, %eax
	movq %rcx, _tail_global(%rip)
#elif defined(TAIL_T_XCHG)
	leaq Ltable(%rip), %rax
	xchgq %rax, _tail_global(%rip)
	xorl %eax, %eax
#elif defined(TAIL_T_STOS)
	leaq Ltable(%rip), %rax
	leaq _tail_global(%rip), %rdi
	stosq
	xorl %eax, %eax
#elif defined(TAIL_T_TAILCALL)
	leaq Ltable(%rip), %rax
	movq %rax, %rdi
	xorl %eax, %eax
	jmp _main
#elif defined(TAIL_T_JCC_OUT)
	leaq Ltable(%rip), %rax
	testq %rdi, %rdi
	jne _main
	xorl %eax, %eax
#elif defined(TAIL_T_W16)
	leaq Ltable(%rip), %rax
	movw $0, %ax
	movq %rax, _tail_global(%rip)
	xorl %eax, %eax
#elif defined(TAIL_T_W32)
	leaq Ltable(%rip), %rax
	movq %rax, %rdx
	xorl %eax, %eax
	movl %edx, %edx
	movq %rdx, _tail_global(%rip)
	xorl %edx, %edx
#elif defined(TAIL_T_RSP_MOV)
	pushq %rbp
	leaq Ltable(%rip), %rax
	xorl %eax, %eax
	movq %rbp, %rsp
#elif defined(TAIL_T_LEAVE)
	pushq %rbp
	leaq Ltable(%rip), %rax
	xorl %eax, %eax
	leave
#elif defined(TAIL_T_ABOVE)
	leaq Ltable(%rip), %rax
	movq %rax, 8(%rsp)
	xorl %eax, %eax
#elif defined(TAIL_T_MERGE)
	leaq Ltable(%rip), %rax
	xorl %eax, %eax
	testq %rdi, %rdi
	je Lt_merge
	pushq %rbx
Lt_merge:
#elif defined(TAIL_T_RANGE)
	subq $0x2000, %rsp
	leaq Ltable(%rip), %rax
	movq %rax, (%rsp)
	xorl %eax, %eax
	addq $0x2000, %rsp
#elif defined(TAIL_T_CALL_OWN)
	xorl %eax, %eax
Lt_own:
	leaq Ltable(%rip), %rcx
	xorl %ecx, %ecx
	callq Lt_own
#elif defined(TAIL_T_UD2)
	leaq Ltable(%rip), %rax
	ud2
#elif defined(TAIL_T_GOT)
	leaq Ltable(%rip), %rdi
	jmpq *_objc_msgSend@GOTPCREL(%rip)
#elif defined(TAIL_T_POP)
	leaq Ltable(%rip), %rax
	pushq %rax
	xorl %eax, %eax
	popq %rcx
	movq %rcx, _tail_global(%rip)
	xorl %ecx, %ecx
#elif defined(TAIL_T_SLOT_LOAD)
	subq $16, %rsp
	leaq Ltable(%rip), %rax
	movq %rax, 8(%rsp)
	xorl %eax, %eax
	movq 8(%rsp), %rcx
	movq %rcx, _tail_global(%rip)
	xorl %ecx, %ecx
	addq $16, %rsp
#elif defined(TAIL_T_PART_CLEAN)
	subq $16, %rsp
	leaq Ltable(%rip), %rax
	movq %rax, 8(%rsp)
	xorl %eax, %eax
	movl $0, 8(%rsp)
	movq 8(%rsp), %rcx
	movq %rcx, _tail_global(%rip)
	xorl %ecx, %ecx
	addq $16, %rsp
#elif defined(TAIL_T_OWN_PREFIX)
	leaq _tail_f(%rip), %rax
	addq $0x40, %rax
	movq %rax, _tail_global(%rip)
	xorl %eax, %eax
#elif defined(TAIL_T_FS)
	leaq Ltable(%rip), %rax
	movq %rax, %fs:8(%rsp)
	xorl %eax, %eax
#elif defined(TAIL_T_LOOP)
Lt_loop:
	movq %rbx, _tail_global(%rip)
	leaq Ltable(%rip), %rbx
	loop Lt_loop
	xorl %ebx, %ebx
#elif defined(TAIL_T_XBEGIN)
	leaq Ltable(%rip), %rbx
	xbegin Lt_xabort
	xorl %ebx, %ebx
	xend
	jmp Lt_xdone
Lt_xabort:
	movq %rbx, _tail_global(%rip)
	xorl %ebx, %ebx
Lt_xdone:
#elif defined(TAIL_JTABLE)
	leaq Ljt(%rip), %rcx
	movslq (%rcx,%rdi,4), %rax
	addq %rcx, %rax
	jmpq *%rax
#else
	movq Ltable(%rip), %rax
#endif
#ifdef TAIL_DICE
	.data_region jt32
	.long 0
	.end_data_region
#endif
#ifdef TAIL_JMP_REG
	jmpq *%rax
	xorl %eax, %eax
#endif
#ifdef TAIL_JCC_AFTER
	testq %rdi, %rdi
	jne Lblock
#endif
#ifdef TAIL_CALL_AFTER
	callq Lblock
#endif
#ifdef TAIL_XBEGIN
	xend
#endif
#ifndef TAIL_FALLTHROUGH
	retq
#endif
#ifdef TAIL_XBEGIN
Lx_abort:
	callq _method_setImplementation
	retq
#endif
#ifdef TAIL_LSDA
	.cfi_endproc
#endif
#if defined(TAIL_JCC_AFTER) || defined(TAIL_CALL_AFTER)
Lblock:
	JMP_ROOT
#endif
#ifdef TAIL_JTABLE
Ljt:
	.long Ltable - Ljt
#endif
Ltable:
	JMP_ROOT
#ifdef TAIL_FSTART
	.globl _tail_mid
_tail_mid:
#endif
	.byte 0x06
Lwindow:                /* its disp32, at Lwindow + 3, is the window */
	movq ROOT + 6(%rip), %rax
	.byte 0x06, 0x06, 0x06, 0x06

	.p2align 4, 0x06        /* not a nop's zero bytes, a window to just past _tail_next */
_tail_next:
	retq

#ifdef TAIL_CYCLE
	.p2align 4
_tail_a:
	retq
La:
	.byte 0x06
	.long Lb - (. + 4)
	.byte 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_b:
	retq
Lb:
	.byte 0x06
	.long La - (. + 4)
	.byte 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_ab_end:
	retq
#endif
#ifdef TAIL_CHAIN
	.p2align 4
_tail_c:
	retq
Lc:
	jmp Ld
	jmp Lw
	.byte 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_d:
	retq
Ld:
	jmp Le
	.byte 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_e:
	retq
Le:
	.byte 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_w:
	retq
Lw:
	.byte 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_u:
	retq
Lu:
	.byte 0x06
	.long Lv - (. + 4)
	.long Lx - (. + 4)
	.byte 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_v:
	retq
Lv:
	.byte 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_x:
	retq
Lx:
	.byte 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_cv_end:
	retq
	.section __DATA,__data
	.p2align 3
_tail_c_pointer:
	.quad Lc
_tail_u_pointer:
	.quad Lu
	.text
#endif
#ifdef TAIL_JMP_OVER
	.p2align 4
_tail_j:
	movq Ljtab(%rip), %rax
	jmp Lover
Ljtab:
	.byte 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06
Lover:                  /* _tail_j + 17: a symbol here would be a function start */
	addq %rdi, %rax
	retq
	.byte 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_j_end:
	retq
#endif
#ifdef TAIL_XCHAIN
	.p2align 4
_tail_xa:
	leaq Lxa(%rip), %rax
	retq
Lxa:
	.byte 0x06
	.long Lxf - (. + 4)
	.byte 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_xb:
	retq
Lxb:
	.byte 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_xc:
	retq
Lxc:
	.byte 0x06
	.long Lxd - (. + 4)
	.byte 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_xd:
	leaq Lxd(%rip), %rax
	retq
Lxd:
	.byte 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_xe:
	retq
Lxe:
	.byte 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_xf:
	retq
Lxf:
	.byte 0x06
	.long Lxb - (. + 4)
	.byte 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_x_end:
	retq
	.section __DATA,__data
	.p2align 3
_tail_xc_pointer:
	.quad Lxc
	.text
#endif
#ifdef TAIL_DUP
	.p2align 4
_tail_dup:
	leaq Ldup_table(%rip), %rax
	retq
Ldup_table:
	.byte 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_dup_next:
	retq
#endif
#ifdef TAIL_T_UNREACHED
	.p2align 4
_tail_enter:            /* enters _tail_f's prefix past its own entry */
	jmp Lt_unreached
#endif
#ifdef TAIL_T_GLOBAL
	.p2align 4
_tail_caller:           /* calls through what _tail_f stored */
	callq *_tail_global(%rip)
	retq
#endif
#ifdef TAIL_LEA_OTHER
	.p2align 4
_tail_other:
	leaq Lwindow(%rip), %rax
	retq
#endif
#ifdef TAIL_HIDDEN
	.p2align 4
_tail_hidden:
	.byte 0x06
Lhidden:
	.long Lwindow - (. + 4)
	.byte 0x06, 0x06
#endif
#ifdef TAIL_DESYNC
	.p2align 4
_tail_desync:
	jmp _tail_f + 2
#endif
#ifdef TAIL_PERSONALITY
	.p2align 4
_tail_p:                /* a DWARF-only FDE (its CFA is rbx), so its CIE names the personality the test re-points */
	.cfi_startproc
	.cfi_personality 155, ___objc_personality_v0
	.cfi_def_cfa %rbx, 16
	retq
	.cfi_endproc
#endif

#ifdef TAIL_SYM
	.set _tail_sym, TAIL_SYM
#endif
#ifdef TAIL_EXP
	.globl _tail_exp
	.set _tail_exp, TAIL_EXP
#endif

#ifdef TAIL_TAINT
	.section __DATA,__data
	.p2align 3
_tail_global:           /* where the T_ cases store */
	.quad 0
	.text
#endif

#ifdef TAIL_REBASE
	.section __DATA,__data
	.p2align 3
_tail_pointer:
	.quad Lwindow
#endif

#ifdef TAIL_SWIFT
	.section __TEXT,__swift5_types,regular,no_dead_strip
	.p2align 2
_tail_swift:
	.long Lwindow - _tail_swift
#endif

#if defined(TAIL_LSDA) || defined(TAIL_PAD)
	.section __TEXT,__gcc_except_tab
	.p2align 2
#ifdef TAIL_LSDA
Lexc_f:
	.byte 0xff, 0xff, 0x01
	.uleb128 0
#endif
#ifdef TAIL_PAD
Lexc_g:
#ifdef TAIL_LPSTART
	.byte 0x00              /* an lpStart, which the reader does not read: no pad is known */
	.quad 0
#else
	.byte 0xff
#endif
	.byte 0xff, 0x01
	.uleb128 Lcs_end - Lcs_begin
Lcs_begin:
	.uleb128 0
	.uleb128 1
	.uleb128 Lwindow - Lg
	.uleb128 0
Lcs_end:
#endif
#endif

#ifdef TAIL_IMP
	.section __TEXT,__objc_methname,cstring_literals
Lclass_name:
	.asciz "TailClass"
Lsel_name:
	.asciz "tailMethod"
	.section __TEXT,__objc_methtype,cstring_literals
Lsel_types:
	.asciz "v16@0:8"
	.section __DATA,__objc_selrefs,literal_pointers,no_dead_strip
	.p2align 3
Lselref:
	.quad Lsel_name
	.section __TEXT,__objc_methlist
	.p2align 2
Lmethods:
	.long 0x8000000c
	.long 1
_tail_m_name:
	.long Lselref - _tail_m_name
_tail_m_types:
	.long Lsel_types - _tail_m_types
_tail_m_imp:
	.long Lwindow - _tail_m_imp
	.section __DATA,__objc_const
	.p2align 3
Lmeta_ro:
	.long 1, 40, 40, 0
	.quad 0, Lclass_name, 0, 0, 0, 0, 0
Lclass_ro:
	.long 0, 8, 8, 0
	.quad 0, Lclass_name, Lmethods, 0, 0, 0, 0
	.section __DATA,__objc_data
	.p2align 3
	.globl _OBJC_METACLASS_$_TailClass
_OBJC_METACLASS_$_TailClass:
	.quad _OBJC_METACLASS_$_NSObject, _OBJC_METACLASS_$_NSObject, __objc_empty_cache, 0, Lmeta_ro
	.globl _OBJC_CLASS_$_TailClass
_OBJC_CLASS_$_TailClass:
	.quad _OBJC_METACLASS_$_TailClass, _OBJC_CLASS_$_NSObject, __objc_empty_cache, 0, Lclass_ro
	.section __DATA,__objc_classlist,regular,no_dead_strip
	.p2align 3
	.quad _OBJC_CLASS_$_TailClass
	.section __DATA,__objc_imageinfo,regular,no_dead_strip
	.long 0, 0
#endif
