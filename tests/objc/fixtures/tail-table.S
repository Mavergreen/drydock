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
 *   HIDDEN       another function's undecodable bytes may encode a rel32 into the table
 *   REBASE       a rebased pointer into the table            FSTART      _tail_mid, a function start in the table
 *   SYM=VA       a local absolute symbol at VA               EXP=VA      a global one, which is exported
 *   DESYNC       a jmp into the middle of _tail_f's load     DICE        data in code in the prefix
 *   PAD          another function's LSDA lands in the table  SWIFT       a __swift5_types relative pointer to it
 *   LPSTART      with PAD, that LSDA has an lpStart
 *   IMP          a relative method list's IMP is the table
 *   PERSONALITY  _tail_p's CIE, whose personality the test re-points into the table (lld writes only indirect ones)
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
	.p2align 4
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
#if defined(TAIL_LEA_OWN)
	leaq Ltable(%rip), %rax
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
#ifndef TAIL_FALLTHROUGH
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
