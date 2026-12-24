/* Fixture: a second local _tail_dup, byte for byte tail-table.S's under TAIL_DUP (tests/objc/objc-tail-test.sh). */
	.text
	.p2align 4
_tail_dup:
	leaq Ldup_table(%rip), %rax
	retq
Ldup_table:
	.byte 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06
	.p2align 4, 0x06
_tail_dup_next:
	retq
