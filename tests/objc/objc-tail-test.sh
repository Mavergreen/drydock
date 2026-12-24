#!/bin/sh
# platform: host-agnostic -- clang22 links x86_64 fixtures against the pinned 10.9 SDK, then reads them as bytes
# spec: src/objc/macho-reader.c tails_compute -- a function's candidate tail (from its prefix's terminator to its next
#       start) is proven data only when nothing can reach it, and objc_image_refs then reports nothing from it; every
#       way in keeps it code (tests/objc/fixtures/tail-table.S). The reader harness's --tails rows name the ways in each
#       candidate has, the first found at its site; the provider sweep, over the fixture group objc-provider-test.sh
#       builds, shows what that leaves reported. TAIL_CASES, when set, runs only the cases it names.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
# spec: build/msc.sh -- SHIPYARD_SCRIPTS, where shipyard's fetchers are (CTest passes it; a standalone run finds it).
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
: "${DRYDOCK_OBJC:?names the built drydock-objc (CTest sets it)}"
: "${DRYDOCK_OBJC_READER_DRIVER:?names the built objc-reader-driver (CTest sets it)}"
FX="$HERE/fixtures"
REF="$ROOT/reference/objc"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-tail-test.XXXXXX")
passed=
trap 'rc=$?; chmod -R u+rw "$T" 2>/dev/null; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/err" ] || tail -5 "$T/err" >&2; exit 1; }

SDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64)
# platform: env -i keeps CPATH and SDKROOT from steering the fixtures away from the pinned SDK.
fxcc() { env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$SDK" -mmacosx-version-min=10.9 "$@"; }
sha() { shasum -a 256 "$1" | cut -c1-64; }
hex() { printf '0x%x' "$(($1))"; }
# sym FILE NAME: NAME's address in FILE, as the harness prints addresses.
sym() { a=$("$NM" "$1" | awk -v s="$2" '$3 == s { print $1; exit }'); [ -n "$a" ] || fail "$1: no symbol $2"; hex "0x$a"; }
# on CASE SECTION: whether to check CASE -- always when TAIL_CASES is unset, else when it names CASE or SECTION.
on() { case " ${TAIL_CASES:-$1} " in *" $1 "* | *" $2 "*) return 0 ;; esac; return 1; }

# ---- the reader harness: each candidate tail and the ways into it ------------------------------------------------
# standalone NAME [FLAGS...]: tail-table.S alone, with FLAGS, at $T/s-NAME.
standalone() { sn=$1; shift; fxcc -DTAIL_STANDALONE "$@" "$FX/tail-table.S" -o "$T/s-$sn" -lobjc || fail "building s-$sn"; }
# row ART FN [ARGS...]: the harness's row for the candidate tail of the function at FN ("" when it has none).
row() { ra=$1 rf=$2; shift 2; "$DRYDOCK_OBJC_READER_DRIVER" --tails "$ra" "$@" | awk -F '\t' -v f="$rf" '$2 == f'; }
# proven NAME ART START END: _tail_f's tail is [START, END) and proven.
proven() {
  on "$1" standalone || return 0
  r=$(row "$2" "$(sym "$2" _tail_f)")
  [ "$r" = "$(printf 'tail\t%s\t%s\t%s\t0x0\tproven' "$(sym "$2" _tail_f)" "$3" "$4")" ] || fail "$1: _tail_f's tail is '$r', want [$3, $4) proven"
}
# kept NAME ART WHY SITE [ARGS...]: _tail_f's tail stays code with WHY among its ways in, and WHY's site is SITE when
# WHY is the only one.
kept() {
  kn=$1 ka=$2 kw=$3 ks=$4; shift 4
  on "$kn" standalone || return 0
  r=$(row "$ka" "$(sym "$ka" _tail_f)" "$@")
  [ -n "$r" ] || fail "$kn: _tail_f has no candidate tail"
  w=$(printf '%s' "$r" | cut -f6) s=$(printf '%s' "$r" | cut -f5)
  case ",$w," in *",$kw,"*) ;; *) fail "$kn: _tail_f's tail is kept for '$w', not $kw" ;; esac
  [ "$w" != "$kw" ] || [ "$s" = "$ks" ] || fail "$kn: _tail_f's tail is kept for $kw at $s, want $ks"
}
# insn ART PATTERN: the address of _tail_f's first instruction whose otool text ("mnemonic operands") matches PATTERN.
insn() {
  ia=$("$OTOOL" -tv "$1" | P=$2 awk '/^_tail_f:$/ { on = 1; next } on && /:$/ { exit }
    on { a = $1; $1 = ""; sub(/^[ \t]+/, ""); gsub(/\t/, " "); if ($0 ~ ENVIRON["P"]) { print a; exit } }')
  [ -n "$ia" ] || fail "$1: no instruction of _tail_f matches $2"
  hex "0x$ia"
}
# sunk NAME ART RULE PATTERN: _tail_f's tail stays code for its lea alone, which tail-taint.c's RULE lets out at the
# instruction PATTERN matches.
sunk() {
  on "$1" standalone || return 0
  r=$(row "$2" "$(sym "$2" _tail_f)")
  [ "$(printf '%s' "$r" | cut -f5-)" = "$(printf '%s\tlea\t%s' "$(insn "$2" "$4")" "$3")" ] ||
    fail "$1: _tail_f's tail is '$r', want lea let out by $3 at $(insn "$2" "$4") ($4)"
}
# u32 FILE OFF / u16 FILE OFF: little-endian, from the file; put32 FILE OFF VALUE: patched in place.
u32() { od -An -tu4 -j "$2" -N4 "$1" | tr -d ' '; }
u16() { od -An -tu2 -j "$2" -N2 "$1" | tr -d ' '; }
put32() {
  b='' i=0
  while [ "$i" -lt 4 ]; do b="$b$(printf '\\%03o' $(( ($3 >> (8 * i)) & 255 )))"; i=$((i + 1)); done
  printf "$b" | dd of="$1" bs=1 seek="$2" conv=notrunc 2>/dev/null
}
# sect FILE NAME: NAME's address and file offset, from otool -l.
sect() {
  "$OTOOL" -l "$1" | awk -v n="$2" '$1 == "sectname" { on = $2 == n } on && $1 == "addr" { a = $2 } on && $1 == "offset" { print a, $2; exit }'
}

if [ "${TAIL_CASES:-}" != provider ]; then
  standalone base
  F=$(sym "$T/s-base" _tail_f)
  # spec: src/objc/macho-reader.c tails_compute -- the table after _tail_f's ret, to _tail_next, is proven.
  proven 'tail_table_proven' "$T/s-base" "$(hex "$F + 8")" "$(sym "$T/s-base" _tail_next)"
  # spec: src/objc/macho-reader.c scan_ins -- a terminator that ends where the next function starts leaves no tail, nor
  #       does a prefix that falls into undecodable bytes or into the next function (Review Focus 2 and 3).
  for fn in _tail_empty _tail_open _tail_into; do
    ! on tail_no_terminator standalone || [ -z "$(row "$T/s-base" "$(sym "$T/s-base" $fn)")" ] ||
      fail "tail_no_terminator: $fn has a candidate tail: $(row "$T/s-base" "$(sym "$T/s-base" $fn)")"
  done
  # spec: src/objc/macho-reader.c tails_compute -- no symbol is needed: with the local ones stripped, still proven.
  "$STRIP" -x "$T/s-base" -o "$T/s-stripped"
  r=$(row "$T/s-stripped" "$F")
  ! on tail_stripped_proven standalone || [ "$(printf '%s' "$r" | cut -f3,6)" = "$(printf '%s\tproven' "$(hex "$F + 8")")" ] ||
    fail "tail_stripped_proven: '$r'"
  # spec: src/objc/macho-reader.c scan_ins -- the prefix runs past its terminator only for a branch beyond it.
  standalone fallthrough -DTAIL_FALLTHROUGH
  proven 'tail_fallthrough' "$T/s-fallthrough" "$(hex "$F + 12")" "$(sym "$T/s-fallthrough" _tail_next)"
  standalone jcc -DTAIL_JCC_AFTER
  proven 'tail_jcc_extends' "$T/s-jcc" "$(hex "$F + 18")" "$(sym "$T/s-jcc" _tail_next)"
  standalone call -DTAIL_CALL_AFTER
  proven 'tail_call_extends' "$T/s-call" "$(hex "$F + 18")" "$(sym "$T/s-call" _tail_next)"
  # spec: src/objc/macho-reader.c scan_ins -- an xbegin's abort target, after the ret, extends the prefix.
  standalone xbegin -DTAIL_XBEGIN
  proven 'tail_xbegin_extends' "$T/s-xbegin" "$(hex "$(insn "$T/s-xbegin" '^callq') + 6")" "$(sym "$T/s-xbegin" _tail_next)"

  standalone jmpreg -DTAIL_JMP_REG
  kept 'tail_after_indirect_jump_counts' "$T/s-jmpreg" indirect-transfer "$(hex "$F + 7")"
  standalone lsda -DTAIL_LSDA
  kept 'tail_lsda_counts' "$T/s-lsda" lsda "$(sym "$T/s-lsda" _tail_f)"
  standalone leaown -DTAIL_LEA_OWN
  sunk 'tail_lea_returned' "$T/s-leaown" ret '^retq'
  # spec: src/objc/tail-taint.c -- a lea of _tail_f's own range that only reads the table, as aws-lc's does, leaves
  #       the tail proven; at a __PAGEZERO under 4 GiB its `and $0xff` no longer clears the address it stores.
  standalone leatable -DTAIL_TAINT -DTAIL_LEA_TABLE
  r=$(row "$T/s-leatable" "$(sym "$T/s-leatable" _tail_f)")
  ! on tail_lea_table_not_foreign_entry standalone || [ "$(printf '%s' "$r" | cut -f5-)" = "$(printf '0x0\tproven')" ] ||
    fail "tail_lea_table_not_foreign_entry: _tail_f's tail is '$r', want proven"
  standalone leazero -DTAIL_TAINT -DTAIL_LEA_TABLE -Wl,-pagezero_size,0x1000
  sunk 'tail_lea_and_small_pagezero' "$T/s-leazero" store '^movq %rax, .*\(%rip\)'
  # spec: src/objc/tail-taint.c -- every other way a lea'd address of _tail_f's own range may leave keeps the tail code,
  #       let out by the rule and at the instruction each names (TAIL_T_ in tests/objc/fixtures/tail-table.S).
  while IFS='|' read -r tn td tr tp; do
    on "$tn" standalone || continue
    standalone "t-$td" -DTAIL_TAINT "-DTAIL_T_$td" </dev/null
    sunk "$tn" "$T/s-t-$td" "$tr" "$tp" </dev/null
  done <<'EOF'
tail_lea_rdx_returned|RDX|ret|^retq
tail_lea_stored_global|GLOBAL|store|^movq %rax, .*\(%rip\)
tail_lea_pushed|PUSH|ret|^retq
tail_lea_call_argument|ARG|call|^callq
tail_lea_through_xmm|XMM|opaque|^movq %rax, %xmm0
tail_lea_slot_unknown_offset|SLOT_INDEX|slot-offset|^movq %rax, \(%rsp,%rcx\)
tail_lea_relative_entry|RELATIVE|store|^movq %rdx, .*\(%rip\)
tail_lea_rsp_alias|ALIAS|rsp-alias|^movq %rsp, %rbp
tail_lea_rsp_alias_lea|ALIAS_LEA|rsp-alias|^leaq 0x8\(%rsp\)
tail_lea_rsp_alias_xmm|ALIAS_XMM|rsp-alias|^movq %rsp, %xmm1
tail_lea_vector_unknown_offset|VEC_INDEX|slot-offset|^movdqu %xmm0, \(%rsp,%rcx\)
tail_lea_vector_load_unknown_offset|VEC_INDEX_LOAD|slot-offset|^movdqu \(%rsp,%rcx\)
tail_lea_mulx|MULX|store|^movq %r8, .*\(%rip\)
tail_lea_adox|ADX|store|^movq %rcx, .*\(%rip\)
tail_lea_opaque_read|OPAQUE|opaque|^popcntq
tail_lea_opaque_slot|OPAQUE_SLOT|opaque|^movdqu \(%rsp\)
tail_lea_opaque_base|OPAQUE_BASE|opaque|^movdqu \(%rax\)
tail_lea_slot_load_unknown_offset|SLOT_LOAD_INDEX|slot-offset|^movq \(%rsp,%rcx,8\)
tail_lea_and_negative|AND16|store|^movq %rax, .*\(%rip\)
tail_lea_cmov|CMOV|store|^movq %rcx, .*\(%rip\)
tail_lea_xor|XOR|store|^movq %rcx, .*\(%rip\)
tail_lea_xchg_store|XCHG|store|^xchgq
tail_lea_stos_store|STOS|opaque|^stosq
tail_lea_tail_call|TAILCALL|exit|^jmp
tail_lea_jcc_out|JCC_OUT|exit|^jne
tail_lea_16bit_write|W16|store|^movq %rax, .*\(%rip\)
tail_lea_32bit_mov|W32|store|^movq %rdx, .*\(%rip\)
tail_lea_rsp_write|RSP_MOV|rsp-write|^movq %rbp, %rsp
tail_lea_leave|LEAVE|rsp-write|^leave
tail_lea_slot_above_entry|ABOVE|ret|^retq
tail_lea_rsp_merge|MERGE|merge|^pushq %rbx
tail_lea_slot_range|RANGE|slot-range|^movq %rax, \(%rsp\)
tail_lea_call_own|CALL_OWN|call|^callq
tail_lea_ud2|UD2|exit|^ud2
tail_lea_got_tail_call|GOT|exit|^jmpq \*
tail_lea_pop_slot|POP|store|^movq %rcx, .*\(%rip\)
tail_lea_slot_load|SLOT_LOAD|store|^movq %rcx, .*\(%rip\)
tail_lea_partial_clean|PART_CLEAN|store|^movq %rcx, .*\(%rip\)
tail_lea_own_prefix|OWN_PREFIX|store|^movq %rax, .*\(%rip\)
tail_lea_fs_never_slot|FS|store|^movq %rax, %fs:
tail_lea_unreached_block|UNREACHED|unreached|^leaq
tail_lea_join_union|JOIN|store|^movq %rax, .*\(%rip\)
tail_lea_loop_back_edge|LOOP|store|^movq %rbx, .*\(%rip\)
tail_lea_xbegin_abort|XBEGIN|store|^movq %rbx, .*\(%rip\)
EOF
  # spec: src/objc/tail-taint.c -- padding no path from _tail_f's entry reaches (nops, int3, ud2) leaves it proven.
  if on tail_lea_unreached_padding standalone; then
    standalone t-padding -DTAIL_TAINT -DTAIL_T_PADDING
    r=$(row "$T/s-t-padding" "$(sym "$T/s-t-padding" _tail_f)")
    [ "$(printf '%s' "$r" | cut -f5-)" = "$(printf '0x0\tproven')" ] || fail "tail_lea_unreached_padding: _tail_f's tail is '$r', want proven"
  fi
  # spec: src/objc/macho-reader.c tails_compute -- a lea'd address called through is an indirect transfer, which keeps
  #       the tail code before the taint is asked.
  standalone t-callreg -DTAIL_TAINT -DTAIL_T_CALLREG
  kept 'tail_lea_called' "$T/s-t-callreg" indirect-transfer "$(insn "$T/s-t-callreg" '^callq \*%rcx')"
  standalone leaother -DTAIL_LEA_OTHER
  kept 'tail_lea_elsewhere_counts' "$T/s-leaother" reference "$(sym "$T/s-leaother" _tail_other)"
  standalone jtable -DTAIL_JTABLE
  kept 'tail_jump_table_counts' "$T/s-jtable" indirect-transfer "$(hex "$F + 14")"
  standalone hidden -DTAIL_HIDDEN
  kept 'tail_branch_hidden_counts' "$T/s-hidden" undecoded "$(hex "$(sym "$T/s-hidden" _tail_hidden) + 1")"
  standalone rebase -DTAIL_REBASE
  kept 'tail_rebased_pointer_counts' "$T/s-rebase" rebased-pointer "$(sym "$T/s-rebase" _tail_pointer)"
  standalone desync -DTAIL_DESYNC
  kept 'tail_desync_counts' "$T/s-desync" desync "$(sym "$T/s-desync" _tail_desync)"
  standalone dice -DTAIL_DICE
  kept 'tail_data_in_code_counts' "$T/s-dice" data-in-code "$(hex "$F + 7")"
  standalone pad -DTAIL_PAD
  F2=$(sym "$T/s-pad" _tail_f)
  kept 'tail_landing_pad_counts' "$T/s-pad" landing-pad "$(hex "$F2 + 14")"
  # spec: src/objc/macho-reader.c tails_compute -- an LSDA whose landing pads it does not read keeps every tail code.
  standalone lpstart -DTAIL_PAD -DTAIL_LPSTART
  kept 'tail_unread_lsda_counts' "$T/s-lpstart" unreadable "$(hex "$F2 + 8")"
  standalone swift -DTAIL_SWIFT
  kept 'tail_swift_pointer_counts' "$T/s-swift" swift-relative "$(sym "$T/s-swift" _tail_swift)"
  standalone imp -DTAIL_IMP
  kept 'tail_relative_imp_counts' "$T/s-imp" imp "$(sym "$T/s-imp" _tail_m_name)"
  # spec: src/objc/macho-reader.c tails_compute -- a symbol of any type there: a local absolute one, and an exported one.
  standalone sym "-DTAIL_SYM=$(hex "$F + 14")"
  [ "$(sym "$T/s-sym" _tail_f)" = "$F" ] || fail 'tail_symbol_inside_counts: the absolute symbol moved _tail_f'
  kept 'tail_symbol_inside_counts' "$T/s-sym" symbol "$(hex "$F + 14")"
  standalone exp "-DTAIL_EXP=$(hex "$F + 14")"
  kept 'tail_export_counts' "$T/s-exp" export "$(hex "$F + 14")"
  # spec: src/objc/macho-reader.c tails_compute -- an analyzer root: a bridge root, and the entry point.
  kept 'tail_bridge_root_counts' "$T/s-base" root "$(hex "$F + 14")" --bridge-root "$(hex "$F + 14")"
  cp "$T/s-base" "$T/s-main"
  p=32 k=0 n=$(u32 "$T/s-main" 16)
  while [ "$k" -lt "$n" ] && [ "$(u32 "$T/s-main" "$p")" != 2147483688 ]; do p=$((p + $(u32 "$T/s-main" $((p + 4))))); k=$((k + 1)); done
  [ "$k" -lt "$n" ] || fail 'tail_entry_point_counts: no LC_MAIN'
  put32 "$T/s-main" $((p + 8)) $((F + 14 - 0x100000000))
  kept 'tail_entry_point_counts' "$T/s-main" root "$(hex "$F + 14")"
  # spec: src/objc/macho-reader.c tail_unwind -- an unwind entry starting there: the first compressed second-level entry
  #       of __unwind_info re-pointed into the table.
  cp "$T/s-base" "$T/s-unwind"
  set -- $(sect "$T/s-unwind" __unwind_info); [ $# = 2 ] || fail 'tail_unwind_start_counts: no __unwind_info'
  uo=$2 io=$(u32 "$T/s-unwind" $(($2 + 20)))
  fo=$(u32 "$T/s-unwind" $((uo + io))) so=$(u32 "$T/s-unwind" $((uo + io + 4)))
  [ "$(u32 "$T/s-unwind" $((uo + so)))" = 3 ] || fail 'tail_unwind_start_counts: the first second-level page is not compressed'
  eo=$((uo + so + $(u16 "$T/s-unwind" $((uo + so + 4)))))
  put32 "$T/s-unwind" "$eo" $(( ($(u32 "$T/s-unwind" "$eo") & 0xFF000000) | (F + 14 - 0x100000000 - fo) ))
  kept 'tail_unwind_start_counts' "$T/s-unwind" unwind-start "$(hex "$F + 14")"
  # spec: src/objc/macho-reader.c tail_cie -- a CIE personality: _tail_p's, re-pointed as a direct pcrel sdata4.
  standalone pers -DTAIL_PERSONALITY
  F3=$(sym "$T/s-pers" _tail_f)
  set -- $(sect "$T/s-pers" __eh_frame); [ $# = 2 ] || fail 'tail_personality_counts: no __eh_frame'
  ea=$(($1)) eo=$2 o=0 done=
  while [ -z "$done" ]; do
    l=$(u32 "$T/s-pers" $((eo + o))); [ "$l" != 0 ] || fail 'tail_personality_counts: no zPR CIE'
    if [ "$(u32 "$T/s-pers" $((eo + o + 4)))" = 0 ] &&
       [ "$(dd if="$T/s-pers" bs=1 skip=$((eo + o + 9)) count=4 2>/dev/null | od -An -c | tr -d ' ')" = 'zPR\0' ]; then
      printf '\033' | dd of="$T/s-pers" bs=1 seek=$((eo + o + 17)) conv=notrunc 2>/dev/null
      put32 "$T/s-pers" $((eo + o + 18)) $(( (F3 + 14 - (ea + o + 18)) & 0xFFFFFFFF ))
      done=1
    fi
    o=$((o + 4 + l))
  done
  kept 'tail_personality_counts' "$T/s-pers" personality "$(hex "$ea + $o - 4 - $l")"
  # spec: src/objc/macho-reader.c scan_enter -- a function start bounds the tail: _tail_mid's, its symbol stripped.
  standalone fstart -DTAIL_FSTART
  "$STRIP" -N _tail_mid "$T/s-fstart" -o "$T/s-fstart-nosym"
  r=$(row "$T/s-fstart-nosym" "$F")
  ! on tail_function_start_inside_counts standalone || [ "$(printf '%s' "$r" | cut -f3,4)" = "$(printf '%s\t%s' "$(hex "$F + 8")" "$(hex "$F + 13")")" ] ||
    fail "tail_function_start_inside_counts: _tail_f's tail is '$r', want it to end at _tail_mid, $(hex "$F + 13")"
  # spec: src/objc/macho-reader.c tails_compute -- without LC_FUNCTION_STARTS there is no candidate tail.
  standalone nofs -Wl,-no_function_starts
  ! on tail_no_function_starts_counts standalone || [ -z "$("$DRYDOCK_OBJC_READER_DRIVER" --tails "$T/s-nofs")" ] || fail "tail_no_function_starts_counts: $("$DRYDOCK_OBJC_READER_DRIVER" --tails "$T/s-nofs")"

  # fnrow NAME ART FN WANT: FN's tail's site and ways in are WANT ("SITE\tWHY"; "proven" alone for a proven one).
  fnrow() {
    on "$1" standalone || return 0
    r=$(row "$2" "$(sym "$2" "$3")")
    case $4 in proven) got=$(printf '%s' "$r" | cut -f6) ;; *) got=$(printf '%s' "$r" | cut -f5,6) ;; esac
    [ "$got" = "$4" ] || fail "$1: $3's tail is '$r', want '$4'"
  }
  # spec: src/objc/macho-reader.c tails_reach -- a tail only other unreached tails point into stays data, so two whose
  #       bytes point into each other are both proven.
  standalone cycle -DTAIL_CYCLE
  fnrow 'tail_garbage_cycle' "$T/s-cycle" _tail_a proven
  fnrow 'tail_garbage_cycle' "$T/s-cycle" _tail_b proven
  # spec: src/objc/macho-reader.c tails_reach -- a tail a reached tail points into is reached: by a decoded jmp, and by
  #       a window.
  standalone chain -DTAIL_CHAIN
  C=$(sym "$T/s-chain" _tail_c) U=$(sym "$T/s-chain" _tail_u)
  fnrow 'tail_chain_reachable' "$T/s-chain" _tail_c "$(printf '%s\trebased-pointer' "$(sym "$T/s-chain" _tail_c_pointer)")"
  fnrow 'tail_chain_reachable' "$T/s-chain" _tail_d "$(printf '%s\treference' "$(hex "$C + 1")")"
  fnrow 'tail_chain_reachable' "$T/s-chain" _tail_e "$(printf '%s\treference' "$(hex "$(sym "$T/s-chain" _tail_d) + 1")")"
  fnrow 'tail_chain_two_targets' "$T/s-chain" _tail_w "$(printf '%s\treference' "$(hex "$C + 6")")"
  fnrow 'tail_chain_window_reachable' "$T/s-chain" _tail_u "$(printf '%s\trebased-pointer' "$(sym "$T/s-chain" _tail_u_pointer)")"
  fnrow 'tail_chain_window_reachable' "$T/s-chain" _tail_v "$(printf '%s\tundecoded' "$(hex "$U + 2")")"
  fnrow 'tail_chain_two_windows' "$T/s-chain" _tail_x "$(printf '%s\tundecoded' "$(hex "$U + 6")")"
  # spec: src/objc/macho-reader.c tails_of -- computed once, at the first query: the tails, the references and the
  #       proven bytes are the same whichever is asked first.
  if on tail_query_order standalone; then
    "$DRYDOCK_OBJC_READER_DRIVER" --tails "$T/s-chain" --refs-first >"$T/order-1" || fail 'tail_query_order: refs first'
    "$DRYDOCK_OBJC_READER_DRIVER" --tails "$T/s-chain" --refs-last >"$T/order-2" || fail 'tail_query_order: refs last'
    cmp -s "$T/order-1" "$T/order-2" || fail "tail_query_order: $(diff "$T/order-1" "$T/order-2" | head -4)"
    grep -q '	proven$' "$T/order-1" || fail 'tail_query_order: no proven tail'
    tail -1 "$T/order-1" | grep -q '^refs	[1-9][0-9]*	proven-bytes	[1-9]' || fail "tail_query_order: $(tail -1 "$T/order-1")"
  fi
  # spec: src/objc/macho-reader.c scan_ins -- a jmp over a table to code after it is no terminator: nothing proven
  #       holds that code.
  standalone jmpover -DTAIL_JMP_OVER
  J=$(sym "$T/s-jmpover" _tail_j)
  if on tail_jmp_over standalone; then
    "$DRYDOCK_OBJC_READER_DRIVER" --tails "$T/s-jmpover" >"$T/jmpover" || fail 'tail_jmp_over: the harness failed'
    while IFS='	' read -r _ _ st en _ w; do
      [ "$w" != proven ] || [ $((st)) -gt $((J + 17)) ] || [ $((J + 17)) -ge $((en)) ] ||
        fail "tail_jmp_over: the code after the table, $(hex "$J + 17"), is in proven [$st, $en)"
    done <"$T/jmpover"
  fi
  # spec: src/objc/macho-reader.c tail_unwind -- an FDE's LSDA's landing pad: _tail_g's, DWARF-only. lld names its LSDA
  #       in __unwind_info too, so the first-level index's LSDA range is emptied: the FDE alone names it.
  standalone fde -DTAIL_PAD -DTAIL_FDE
  set -- $(sect "$T/s-fde" __unwind_info); [ $# = 2 ] || fail 'tail_fde_landing_pad_counts: no __unwind_info'
  uo=$2 io=$(u32 "$T/s-fde" $(($2 + 20))) in=$(u32 "$T/s-fde" $(($2 + 24)))
  put32 "$T/s-fde" $((uo + io + 8)) "$(u32 "$T/s-fde" $((uo + io + (in - 1) * 12 + 8)))"
  kept 'tail_fde_landing_pad_counts' "$T/s-fde" landing-pad "$(hex "$(sym "$T/s-fde" _tail_f) + 14")"
  # spec: src/objc/macho-reader.c tail_cie -- an __eh_frame CIE that does not read keeps every tail code: s-pers's zPR
  #       CIE, its R made an augmentation the reader does not know. Read through its FDE: a CIE no FDE references
  #       carries no entry vector, so its parse failure cannot hide one.
  if on tail_unread_eh_frame_counts standalone; then
    standalone ehbad -DTAIL_PERSONALITY
    set -- $(sect "$T/s-ehbad" __eh_frame); [ $# = 2 ] || fail 'tail_unread_eh_frame_counts: no __eh_frame'
    eo=$2 o=0 done=
    while [ -z "$done" ]; do
      l=$(u32 "$T/s-ehbad" $((eo + o))); [ "$l" != 0 ] || fail 'tail_unread_eh_frame_counts: no zPR CIE'
      if [ "$(u32 "$T/s-ehbad" $((eo + o + 4)))" = 0 ] &&
         [ "$(dd if="$T/s-ehbad" bs=1 skip=$((eo + o + 9)) count=4 2>/dev/null | od -An -c | tr -d ' ')" = 'zPR\0' ]; then
        printf 'Q' | dd of="$T/s-ehbad" bs=1 seek=$((eo + o + 11)) conv=notrunc 2>/dev/null
        done=1
      fi
      o=$((o + 4 + l))
    done
    kept 'tail_unread_eh_frame_counts' "$T/s-ehbad" unreadable "$(hex "$(sym "$T/s-ehbad" _tail_f) + 8")"
  fi
  # unread_all NAME ART: ART has candidate tails, and every one is kept as unreadable.
  unread_all() {
    "$DRYDOCK_OBJC_READER_DRIVER" --tails "$2" >"$T/rows" || fail "$1: the harness failed"
    [ -s "$T/rows" ] || fail "$1: no candidate tail"
    ! grep -v ',*unreadable$' "$T/rows" >/dev/null || fail "$1: $(grep -v 'unreadable$' "$T/rows" | head -1)"
  }
  # dyld_info ART FIELD: LC_DYLD_INFO_ONLY's FIELD (rebase_off, export_off), from otool -l.
  dyld_info() { "$OTOOL" -l "$1" | awk -v f="$2" '$1 == f { print $2; exit }'; }
  # spec: src/objc/macho-reader.c tails_compute -- a rebase slot that does not read keeps every tail code: s-rebase's
  #       one slot moved into __PAGEZERO (11 22 00 51: pointer, segment 2 offset 0, once; segment 2 made 0).
  if on tail_unread_rebase_counts standalone; then
    cp "$T/s-rebase" "$T/s-rbbad"
    ro=$(dyld_info "$T/s-rbbad" rebase_off); [ -n "$ro" ] || fail 'tail_unread_rebase_counts: no rebase_off'
    [ "$(od -An -tx1 -j "$ro" -N4 "$T/s-rbbad" | tr -d ' ')" = 11220051 ] ||
      fail "tail_unread_rebase_counts: rebase opcodes $(od -An -tx1 -j "$ro" -N4 "$T/s-rbbad")"
    printf '\040' | dd of="$T/s-rbbad" bs=1 seek=$((ro + 1)) conv=notrunc 2>/dev/null
    unread_all 'tail_unread_rebase_counts' "$T/s-rbbad"
  fi
  # spec: src/objc/macho-reader.c tail_lc -- an export trie that does not read keeps every tail code: s-base's root
  #       node given a terminal larger than the trie.
  if on tail_unread_exports_counts standalone; then
    cp "$T/s-base" "$T/s-exbad"
    xo=$(dyld_info "$T/s-exbad" export_off); [ -n "$xo" ] || fail 'tail_unread_exports_counts: no export_off'
    printf '\177' | dd of="$T/s-exbad" bs=1 seek="$xo" conv=notrunc 2>/dev/null
    unread_all 'tail_unread_exports_counts' "$T/s-exbad"
  fi
fi

# ---- declared tail excuses --------------------------------------------------------------------------------------
# spec: src/objc/macho-reader.c tail_excuses -- an excuse waives only the lea-taint walk, for the one function its symbol
#       names while that function's bytes [F, end) hash as declared and TR_LEA is its tail's only way in; otherwise
#       the tail is as it was, and the outcome says why.
# drop_start ART VA: ART's LC_FUNCTION_STARTS without VA, re-encoded in place and padded with zeros.
drop_start() {
  set -- "$1" "$(($2))" $("$OTOOL" -l "$1" | awk '/cmd LC_FUNCTION_STARTS/ { f = 1 } f && /dataoff/ { o = $2 } f && /datasize/ { print o, $2; exit }')
  [ $# = 4 ] || return 1
  tb=$(($("$OTOOL" -l "$1" | awk '/segname __TEXT$/ { getline; print $2; exit }')))
  od -An -v -tu1 -j "$3" -N "$4" "$1" | awk -v drop="$2" -v base="$tb" -v size="$4" '
    { for (i = 1; i <= NF; i++) b[n++] = $i }
    END {
      a = base; v = 0; sh = 1; m = 0
      for (i = 0; i < n; i++) { v += (b[i] % 128) * sh; sh *= 128; if (b[i] < 128) { if (!v) break; a += v; if (a != drop) s[m++] = a; v = 0; sh = 1 } }
      p = base; k = 0
      for (j = 0; j < m; j++) { d = s[j] - p; p = s[j]; do { c = d % 128; d = int(d / 128); o[k++] = c + (d ? 128 : 0) } while (d) }
      while (k < size) o[k++] = 0
      for (j = 0; j < k; j++) printf "\\%03o", o[j]
    }' >"$1.fs" || return 1
  printf "$(cat "$1.fs")" | dd of="$1" bs=1 seek="$3" conv=notrunc 2>/dev/null
}
# fhash ART NAME: the SHA-256 of NAME's bytes from its start to its tail's end (__TEXT is file offset 0 here).
fhash() {
  hf=$(sym "$1" "$2"); he=$(row "$1" "$hf" | cut -f4)
  [ -n "$he" ] || fail "$1: $2 has no candidate tail"
  dd if="$1" bs=1 skip=$((hf - 0x100000000)) count=$((he - hf)) 2>/dev/null | shasum -a 256 | cut -c1-64
}
if [ "${TAIL_CASES:-}" != provider ]; then
  # excused NAME ART SYMBOL SHA OUTCOME [FN]: FN's (default _tail_f) row and SYMBOL's excuse "x" outcome, OUTCOME "applied
  #       padding N other M" (its tail proven and marked) or "not-applied REASON[ DISPROVERS]" (its row as without it);
  #       XOTHER, when set, is the count of unreached other code the excuse declares.
  excused() {
    en=$1 ea=$2 es=$3 eh=$4 eo=$5 ef=${6:-_tail_f}
    on "$en" excuse || return 0
    "$DRYDOCK_OBJC_READER_DRIVER" --tails "$ea" --tail-excuse x "$es" "$eh" ${XOTHER:+--tail-excuse-other "$XOTHER"} >"$T/xout" ||
      fail "$en: the harness failed"
    f=$(sym "$ea" "$ef")
    r=$(awk -F '\t' -v f="$f" '$1 == "tail" && $2 == f' "$T/xout")
    x=$(awk -F '\t' '$1 == "excuse" { $1 = $2 = ""; sub(/^  /, ""); print }' "$T/xout")
    case $eo in
      applied*)
        set -- $eo
        [ "$(printf '%s' "$r" | cut -f5-)" = "$(printf '0x0\tproven\texcused:x')" ] || fail "$en: $ef's tail is '$r', want proven, excused:x"
        printf '%s\n' "$x" | awk -v p="$3" -v o="$5" '$1 == "applied" && $4 == "padding" && $5 == p && $6 == "other" && $7 == o { ok = 1 } END { exit !ok }' ||
          fail "$en: the excuse says '$x', want applied, padding $3, other $5"
        ;;
      *)
        [ "$x" = "$eo" ] || fail "$en: the excuse says '$x', want '$eo'"
        "$DRYDOCK_OBJC_READER_DRIVER" --tails "$ea" | awk -F '\t' -v f="$f" '$1 == "tail" && $2 == f' >"$T/xbase"
        [ "$r" = "$(cat "$T/xbase")" ] || fail "$en: $ef's tail is '$r' with the excuse, '$(cat "$T/xbase")' without it"
        ;;
    esac
  }
  standalone leaown -DTAIL_LEA_OWN
  H=$(fhash "$T/s-leaown" _tail_f)
  excused tail_excuse_applies "$T/s-leaown" _tail_f "$H" 'applied padding 0 other 0'
  # spec: src/objc/macho-reader.c tail_excuses -- an applied excuse names the walk's refusal it waives, and where.
  ! on tail_excuse_names_waived excuse || [ "$(grep '^excuse' "$T/xout" | cut -f13-)" = "$(printf 'waives\tret\t%s' "$(insn "$T/s-leaown" '^retq')")" ] ||
    fail "tail_excuse_names_waived: the excuse says '$(grep '^excuse' "$T/xout")', want it to waive ret at the retq"
  excused tail_excuse_wrong_hash "$T/s-leaown" _tail_f "$(printf '%s' "$H" | tr 0-9a-f 1-9a-f0)" 'not-applied hash-mismatch'
  excused tail_excuse_wrong_symbol "$T/s-leaown" _tail_nosuch "$H" 'not-applied symbol-absent'
  standalone leaown-data -DTAIL_LEA_OWN -DTAIL_TAINT
  excused tail_excuse_not_a_function "$T/s-leaown-data" _tail_global "$H" 'not-applied not-a-function-start'
  if on tail_excuse_two_symbols excuse; then
    fxcc -DTAIL_STANDALONE -DTAIL_DUP "$FX/tail-dup.S" "$FX/tail-table.S" -o "$T/s-dup" -lobjc || fail 'building s-dup'
    [ "$("$NM" "$T/s-dup" | awk '$3 == "_tail_dup"' | wc -l | tr -d ' ')" = 2 ] || fail 'tail_excuse_two_symbols: want two _tail_dup'
    excused tail_excuse_two_symbols "$T/s-dup" _tail_dup "$(fhash "$T/s-dup" _tail_dup)" 'not-applied symbol-not-unique' _tail_dup
  fi
  standalone leaown-rebase -DTAIL_LEA_OWN -DTAIL_REBASE
  excused tail_excuse_other_disprover "$T/s-leaown-rebase" _tail_f "$(fhash "$T/s-leaown-rebase" _tail_f)" \
    'not-applied other-disprover rebased-pointer'
  standalone t-unreached -DTAIL_TAINT -DTAIL_T_UNREACHED
  # spec: src/objc/macho-reader.c tail_excuses -- unreached other code refuses the excuse unless it declares that count.
  excused tail_excuse_unreached_other "$T/s-t-unreached" _tail_f "$(fhash "$T/s-t-unreached" _tail_f)" \
    'not-applied unreached-other other 3 declared 0'
  XOTHER=2; excused tail_excuse_unreached_other_miscounted "$T/s-t-unreached" _tail_f "$(fhash "$T/s-t-unreached" _tail_f)" \
    'not-applied unreached-other other 3 declared 2'; unset XOTHER
  XOTHER=3; excused tail_excuse_unreached_other_declared "$T/s-t-unreached" _tail_f "$(fhash "$T/s-t-unreached" _tail_f)" \
    'applied padding 0 other 3'; unset XOTHER
  standalone t-padesc -DTAIL_TAINT -DTAIL_T_PADDING -DTAIL_T_ESCAPE
  excused tail_excuse_unreached_padding "$T/s-t-padesc" _tail_f "$(fhash "$T/s-t-padesc" _tail_f)" 'applied padding 6 other 0'
  standalone xchain -DTAIL_XCHAIN
  # spec: src/objc/macho-reader.c tail_excuses_attribute -- a tail only an excused table's window kept is proven with
  #       it, and names the excuse, so retiring the excuse visibly re-blocks it.
  if on tail_excuse_attributes excuse; then
    xa=$(sym "$T/s-xchain" _tail_xa) xb=$(sym "$T/s-xchain" _tail_xb) xf=$(sym "$T/s-xchain" _tail_xf)
    [ "$(row "$T/s-xchain" "$xb" | cut -f6)" = undecoded ] || fail "tail_excuse_attributes: without the excuse _tail_xb's tail is '$(row "$T/s-xchain" "$xb")'"
    "$DRYDOCK_OBJC_READER_DRIVER" --tails "$T/s-xchain" --tail-excuse x _tail_xa "$(fhash "$T/s-xchain" _tail_xa)" >"$T/xout"
    [ "$(awk -F '\t' -v f="$xa" '$1 == "tail" && $2 == f' "$T/xout" | cut -f5-)" = "$(printf '0x0\tproven\texcused:x')" ] ||
      fail "tail_excuse_attributes: _tail_xa's tail is '$(awk -F '\t' -v f="$xa" '$2 == f' "$T/xout")'"
    [ "$(awk -F '\t' -v f="$xb" '$1 == "tail" && $2 == f' "$T/xout" | cut -f5-)" = "$(printf '0x0\tproven\texcused-via:x')" ] ||
      fail "tail_excuse_attributes: _tail_xb's tail is '$(awk -F '\t' -v f="$xb" '$2 == f' "$T/xout")', want proven, excused-via:x"
    [ "$(awk -F '\t' -v f="$xf" '$1 == "tail" && $2 == f' "$T/xout" | cut -f5-)" = "$(printf '0x0\tproven\texcused-via:x')" ] ||
      fail "tail_excuse_attributes: _tail_xf's tail is '$(awk -F '\t' -v f="$xf" '$2 == f' "$T/xout")', want proven, excused-via:x"
    awk -F '\t' '$1 == "excuse" && $3 == "applied" && $11 == "also" && $12 == 2 { ok = 1 } END { exit !ok }' "$T/xout" ||
      fail "tail_excuse_attributes: the excuse says '$(grep '^excuse' "$T/xout")', want also 2"
  fi
  # spec: src/objc/macho-reader.c tail_excuses_settle -- an excused tail a reached tail's window still reaches keeps
  #       its row as without the excuse, its rule and site too.
  excused tail_excuse_reached_by_window "$T/s-xchain" _tail_xd "$(fhash "$T/s-xchain" _tail_xd)" 'not-applied other-disprover undecoded' _tail_xd
  excused tail_excuse_no_lea "$T/s-xchain" _tail_xe "$(fhash "$T/s-xchain" _tail_xe)" 'not-applied no-lea' _tail_xe
  # spec: src/objc/macho-reader.c tail_excuses -- an excuse the walk does not need is no excuse, and claims nothing.
  excused tail_excuse_walk_passes "$T/s-leatable" _tail_f "$(fhash "$T/s-leatable" _tail_f)" 'not-applied walk-passes'
  # A prefix of more instructions than the walk decodes: what it leaves unreached is unknown, so no count applies.
  if on tail_excuse_undecidable excuse; then
    printf '\t.text\n\t.globl _main\n_main:\n\txorl %%eax, %%eax\n\tretq\n\t.p2align 4\n_tail_big:\n\t.rept 262145\n\tnop\n\t.endr\n%s\n' \
      '	leaq Lbig(%rip), %rax
	retq
Lbig:
	.byte 6, 6, 6, 6
	.p2align 4, 0x06
_tail_big_end:
	retq' >"$T/big.S"
    fxcc "$T/big.S" -o "$T/s-big" || fail 'building s-big'
    excused tail_excuse_undecidable "$T/s-big" _tail_big "$(fhash "$T/s-big" _tail_big)" \
      'not-applied unreached-other other undecidable declared 0' _tail_big
    XOTHER=1; excused tail_excuse_undecidable_declared "$T/s-big" _tail_big "$(fhash "$T/s-big" _tail_big)" \
      'not-applied unreached-other other undecidable declared 1' _tail_big; unset XOTHER
  fi
  # A symbol inside _tail_f's prefix, its function start dropped after the link, names no function start.
  if on tail_excuse_interior_symbol excuse; then
    standalone inner -DTAIL_LEA_OWN -DTAIL_INNER
    drop_start "$T/s-inner" "$(sym "$T/s-inner" _tail_f_inner)" || fail 'tail_excuse_interior_symbol: dropping the start failed'
    hi=$(sym "$T/s-inner" _tail_f_inner) he=$(row "$T/s-inner" "$(sym "$T/s-inner" _tail_f)" | cut -f4)
    [ -n "$he" ] || fail 'tail_excuse_interior_symbol: _tail_f has no candidate tail after the start is dropped'
    excused tail_excuse_interior_symbol "$T/s-inner" _tail_f_inner \
      "$(dd if="$T/s-inner" bs=1 skip=$((hi - 0x100000000)) count=$((he - hi)) 2>/dev/null | shasum -a 256 | cut -c1-64)" \
      'not-applied not-a-function-start'
  fi
fi

# ---- the provider sweep -------------------------------------------------------------------------------------------
if on provider provider; then
  mkdir -p "$T/root/bin" "$T/ev" "$T/out"
  # spec: tests/objc/lib/objc_fixture_provider.sh -- static_lib and declare_prefix, as objc-provider-test.sh uses them.
  . "$HERE/lib/objc_fixture_provider.sh"
  TAB_GROUP='{ "provider_id" : "fixture.nswindow.tabbing.v1", "class" : "NSWindow", "guard" : "absent-only",
      "activation_root" : "__fixture_objc_activate_table", "required_frameworks" : [ "AppKit" ],
      "framework_policy" : "strong-linked-before-root", "methods" : [
        { "kind" : "-", "selector" : "tabbingIdentifier", "encoding" : "@16@0:8", "implementation_symbol" : "FixtureTab_tabbingIdentifier" },
        { "kind" : "-", "selector" : "setTabbingIdentifier:", "encoding" : "v24@0:8@16", "implementation_symbol" : "FixtureTab_setTabbingIdentifier" },
        { "kind" : "-", "selector" : "tabbingMode", "encoding" : "q16@0:8", "implementation_symbol" : "FixtureTab_tabbingMode" },
        { "kind" : "-", "selector" : "setTabbingMode:", "encoding" : "v24@0:8q16", "implementation_symbol" : "FixtureTab_setTabbingMode" },
        { "kind" : "+", "selector" : "allowsAutomaticWindowTabbing", "encoding" : "c16@0:8", "implementation_symbol" : "FixtureTab_allowsAutomaticWindowTabbing" },
        { "kind" : "+", "selector" : "setAllowsAutomaticWindowTabbing:", "encoding" : "v20@0:8c16", "implementation_symbol" : "FixtureTab_setAllowsAutomaticWindowTabbing" } ] }'
  TAB_SELS='tabbingIdentifier setTabbingIdentifier: tabbingMode setTabbingMode: allowsAutomaticWindowTabbing setAllowsAutomaticWindowTabbing:'
  # The fixture group as objc-provider-test.sh's group_prefix builds it: table-provider.m (ARC, -Os), schema 2.
  P="$T/g-tab"
  mkdir -p "$P/lib" "$P/share/recaulk" "$P.objects"
  fxcc -Os -fobjc-arc -fno-modules -fno-autolink -fPIC -Wall -c "$FX/table-provider.m" -o "$P.objects/table-provider.o" ||
    fail 'compiling table-provider.m'
  printf '%s  table-provider.m\n' "$(sha "$FX/table-provider.m")" >"$P.inputs"
  static_lib "$P/lib/libfixture-objc.a" "$P.objects/table-provider.o"
  declare_prefix "$P" "$P.inputs"
  awk -v g="$(printf '%s' "$TAB_GROUP" | tr '\n' ' ')" '
    /"schema" : 1,/ { sub(/1,/, "2,") }
    /"providers" : \[$/ { print "  \"providers\" : [ " g " ],"; skip = 1; next }
    skip && /^  \],$/ { skip = 0; next }
    !skip' "$P/share/recaulk/objc-providers.json" >"$P.decl" && mv "$P.decl" "$P/share/recaulk/objc-providers.json"
  # consumer NAME [CC-FLAGS...]: table-consumer.m and tail-table.S, with CC-FLAGS, linked with the group at
  #       $T/root/bin/t-NAME, as the helper's link-args say.
  consumer() {
    cn=$1; shift
    rc=0; "$DRYDOCK_OBJC" link-args --prefix "$P" --link-map "$T/root/bin/t-$cn.map" >"$T/args" 2>"$T/err" || rc=$?
    [ "$rc" = 0 ] || fail "link args: exit $rc"
    while IFS= read -r line; do set -- "$@" "$line"; done <"$T/args"
    fxcc -O1 "$FX/table-consumer.m" "$FX/tail-table.S" "$@" -o "$T/root/bin/t-$cn" || fail "linking t-$cn"
  }
  # sweep NAME [PRESTRIP]: build evidence for t-NAME, then a strict analysis with the group; rc and $T/report.
  sweep() {
    a="$T/root/bin/t-$1"
    rc=0; "$DRYDOCK_OBJC" evidence --artifact "$a" --prestrip "${2:-$a}" --source-root "$FX" --link-map "$a.map" \
      --provider-prefix "$P" --references "$REF" --output "$T/ev/$1.json" 2>"$T/err" || rc=$?
    [ "$rc" = 0 ] || fail "$1: build evidence exit $rc"
    rc=0; "$DRYDOCK_OBJC" analyze --artifact "$a" --root "$T/root" --references "$REF" --report "$T/out/$1.json" --mode strict \
      --build-evidence "$T/ev/$1.json" --provider-prefix "$P" 2>"$T/err" || rc=$?
    ln -sf "$T/out/$1.json" "$T/report"
  }
  tab_verdict() { grep "\"selector\": \"$1\"" "$T/report" | grep '"function": "_main"' | sed -n 's/.*"verdict": "\([^"]*\)".*/\1/p' | sort -u | tr '\n' ' '; }
  # entered NAME SITE KIND: cannot-measure, its one provider-foreign-entry SITE KIND the explored root, no member provided.
  entered() {
    [ "$rc" = 4 ] || fail "$1: exit $rc, want 4"
    [ "$(grep -c '"code": "provider-foreign-entry"' "$T/report")" = 1 ] || fail "$1: $(grep -c '"code": "provider-foreign-entry"' "$T/report") foreign entries, want 1"
    grep '"code": "provider-foreign-entry"' "$T/report" | grep -F -- ": $2 (in " | grep -F ") $3 0x" | grep -F '(in ___fixture_objc_activate_table)' >/dev/null ||
      fail "$1: the foreign entry is not $2 $3 the root: $(grep -F '"code"' "$T/report" | head -3)"
    for s in $TAB_SELS; do [ "$(tab_verdict "$s")" = "unsupported " ] || fail "$1: $s is '$(tab_verdict "$s")', want unsupported"; done
  }
  tf() { sym "$T/root/bin/t-$1" _tail_f; }

  # spec: src/objc/macho-reader.c objc_image_refs -- the proven table neither branches nor may encode: the group is active.
  consumer base; sweep base
  [ "$rc" = 0 ] || fail "tail_table_not_foreign_entry: exit $rc: $(grep -F '"code"' "$T/report" | head -3)"
  ! grep -F provider-foreign-entry "$T/report" >/dev/null || fail 'tail_table_not_foreign_entry: a foreign entry is reported'
  for s in $TAB_SELS; do [ "$(tab_verdict "$s")" = "provided " ] || fail "tail_table_not_foreign_entry: $s is '$(tab_verdict "$s")', want provided"; done
  # spec: src/objc/tail-taint.c -- so does a lea of it that only reads it, as aws-lc's does.
  if on tail_lea_table_not_foreign_entry provider; then
    consumer leatable -DTAIL_TAINT -DTAIL_LEA_TABLE; sweep leatable
    [ "$rc" = 0 ] || fail "tail_lea_table_not_foreign_entry: exit $rc: $(grep -F '"code"' "$T/report" | head -3)"
    ! grep -F provider-foreign-entry "$T/report" >/dev/null || fail 'tail_lea_table_not_foreign_entry: a foreign entry is reported'
    for s in $TAB_SELS; do [ "$(tab_verdict "$s")" = "provided " ] || fail "tail_lea_table_not_foreign_entry: $s is '$(tab_verdict "$s")', want provided"; done
  fi
  # spec: src/objc/main.c "objc-api scoped deviations" -- a declared tail excuse, through --exceptions, proves the
  #       lea'd table the taint walk refuses, and says so; a wrong hash leaves it refused; a malformed record is
  #       cannot-measure.
  if on tail_excuse_end_to_end provider; then
    XR='constant table read by hand-written asm; prover limit'
    consumer xleaown -DTAIL_LEA_OWN
    XA="$T/root/bin/t-xleaown"
    XN=xleaown XS=_tail_f
    # xrecord HASH [EXTRA-KEYS]: the evidence file $T/x.json with the one record "x" for $XS in t-$XN, and its
    #       --exceptions list.
    xrecord() {
      printf '{"schema":1,"kind":"objc-exceptions","records":[{"record":"tail-excuse","id":"x","artifact_glob":"bin/t-%s",'"${2:-}"'"symbol":"%s","function_sha256":"%s","basis":{"kind":"prover-limit","proof":"p"},"reviewer":"r","review_reason":"%s","retire_when":"w"}]}\n' "$XN" "$XS" "$1" "$XR" >"$T/x.json"
      printf '%s\tx\t%s\n' "$T/x.json" "$XR" >"$T/x.list"
    }
    # xsweep NAME: sweep t-$XN, with the exceptions list, to the report $T/out/xNAME.json.
    xsweep() {
      XA="$T/root/bin/t-$XN"
      rc=0; [ -f "$T/ev/$XN.json" ] || "$DRYDOCK_OBJC" evidence --artifact "$XA" --prestrip "$XA" --source-root "$FX" --link-map "$XA.map" \
        --provider-prefix "$P" --references "$REF" --output "$T/ev/$XN.json" 2>"$T/err" || rc=$?
      [ "$rc" = 0 ] || fail "$XN: build evidence exit $rc"
      rc=0; "$DRYDOCK_OBJC" analyze --artifact "$XA" --root "$T/root" --references "$REF" --report "$T/out/x$1.json" --mode strict \
        --build-evidence "$T/ev/$XN.json" --provider-prefix "$P" --exceptions "$T/x.list" 2>"$T/err" || rc=$?
      ln -sf "$T/out/x$1.json" "$T/report"
    }
    XH=$(fhash "$XA" _tail_f)
    xrecord "$XH"; xsweep ok
    [ "$rc" = 0 ] || fail "tail_excuse_end_to_end: exit $rc: $(grep -F '"code"' "$T/report" | head -3)"
    ! grep -F provider-foreign-entry "$T/report" >/dev/null || fail 'tail_excuse_end_to_end: a foreign entry is reported'
    grep -F "\"record\": \"tail-excuse\"" "$T/report" | grep -F '"outcome": "applied"' | grep -F "\"function\": \"$(tf xleaown)\"" |
      grep -F '"unreached_padding": 0, "unreached_other": 0' | grep -F '"also_proves_count": 0, "also_proves": []}' |
      grep -F "\"waived_rule\": \"ret\", \"waived_sink\": \"$(insn "$XA" '^retq')\"" >/dev/null ||
      fail "tail_excuse_end_to_end: the report says $(grep -F tail-excuse "$T/report")"
    grep -F "objc-compat: deviation: x applies to the tail of _tail_f at $(tf xleaown) " "$T/err" |
      grep -F "it waives the walk's ret at $(insn "$XA" '^retq'); its prefix leaves unreached padding 0, other 0; it also proves 0 other tails" >/dev/null ||
      fail "tail_excuse_end_to_end: stderr says $(grep -F deviation "$T/err")"
    xrecord "$(printf '%s' "$XH" | tr 0-9a-f 1-9a-f0)"; xsweep hash
    entered 'tail_excuse_end_to_end_wrong_hash' "$(hex "$(tf xleaown) + 8")" 'branches to'
    grep -F '"outcome": "not-applied", "reason": "hash-mismatch"' "$T/report" >/dev/null || fail "tail_excuse_end_to_end_wrong_hash: the report says $(grep -F tail-excuse "$T/report")"
    grep -F 'objc-compat: deviation: x applies to no tail (hash-mismatch)' "$T/err" >/dev/null || fail "tail_excuse_end_to_end_wrong_hash: stderr says $(grep -F deviation "$T/err")"
    xn=0
    for m in '"selector":"s",' '"record":"tail",' glob escape '"unreached_other":{"count":0,"statement":"s"},' '"unreached_other":{"count":3},' \
             '"unreached_other":{"count":3,"statement":"s","x":1},'; do
      xn=$((xn + 1))
      case $m in
        '"record"'*) xrecord "$XH"; sed 's/"record":"tail-excuse"/"record":"tail"/' "$T/x.json" >"$T/x2" && mv "$T/x2" "$T/x.json" ;;
        glob) xrecord "$XH"; sed 's|"artifact_glob":"bin/t-xleaown"|"artifact_glob":"bin/t-xlea*"|' "$T/x.json" >"$T/x2" && mv "$T/x2" "$T/x.json" ;;
        escape) xrecord "$XH"; sed 's|"artifact_glob":"bin/t-xleaown"|"artifact_glob":"bin/t-xlea\\\\own"|' "$T/x.json" >"$T/x2" && mv "$T/x2" "$T/x.json"
                grep -F '"artifact_glob":"bin/t-xlea\\own"' "$T/x.json" >/dev/null || fail 'tail_excuse_malformed (escape): no escaped glob' ;;
        *) xrecord "$XH" "$m" ;;
      esac
      xsweep "bad$xn"
      [ "$rc" = 4 ] || fail "tail_excuse_malformed ($m): exit $rc, want 4"
      grep -F '"code": "malformed-exception"' "$T/report" >/dev/null || fail "tail_excuse_malformed ($m): no malformed-exception"
    done
    xrecord "$(printf '%s' "$XH" | tr a-f A-F)"; xsweep upper
    [ "$rc" = 4 ] && grep -F '"code": "malformed-exception"' "$T/report" >/dev/null || fail "tail_excuse_malformed (uppercase hash): exit $rc"
    # Two records for one symbol are cannot-measure.
    xrecord "$XH"; sed 's/"records":\[\(.*\)\]}$/"records":[\1,\1]}/; s/"id":"x"/"id":"y"/2' "$T/x.json" >"$T/x2" && mv "$T/x2" "$T/x.json"
    printf '%s\ty\t%s\n' "$T/x.json" "$XR" >>"$T/x.list"
    [ "$(grep -o '"symbol":"_tail_f"' "$T/x.json" | wc -l | tr -d ' ')" = 2 ] || fail 'tail_excuse_duplicate_symbol: the evidence has no two records'
    xsweep dup
    [ "$rc" = 4 ] && grep -F '"code": "malformed-exception"' "$T/report" | grep -F 'two tail excuses' >/dev/null ||
      fail "tail_excuse_duplicate_symbol: exit $rc: $(grep -F '"code"' "$T/report" | head -2)"
    # spec: src/objc/main.c scope_tail_excuses -- a record scoping never reached is not-evaluated, not a glob mismatch:
    #       after the duplicate, z (its glob matches); after a line naming no record, x.
    xrecord "$XH"; sed 's/"records":\[\(.*\)\]}$/"records":[\1,\1,\1]}/; s/"id":"x"/"id":"y"/2; s/"id":"x"/"id":"z"/2; s/"symbol":"_tail_f"/"symbol":"_tail_z"/3' \
      "$T/x.json" >"$T/x2" && mv "$T/x2" "$T/x.json"
    printf '%s\ty\t%s\n%s\tz\t%s\n' "$T/x.json" "$XR" "$T/x.json" "$XR" >>"$T/x.list"
    [ "$(grep -o '"id":"[xyz]","artifact_glob":"bin/t-xleaown","symbol":"_tail_[fz]"' "$T/x.json" | tr '\n' ' ')" = \
      '"id":"x","artifact_glob":"bin/t-xleaown","symbol":"_tail_f" "id":"y","artifact_glob":"bin/t-xleaown","symbol":"_tail_f" "id":"z","artifact_glob":"bin/t-xleaown","symbol":"_tail_z" ' ] ||
      fail "tail_excuse_unscoped_after_duplicate: the evidence is $(cat "$T/x.json")"
    xsweep dupz
    [ "$rc" = 4 ] || fail "tail_excuse_unscoped_after_duplicate: exit $rc, want 4"
    grep -F '"id": "z", "record": "tail-excuse"' "$T/report" | grep -F '"outcome": "not-applied", "reason": "not-evaluated"' >/dev/null ||
      fail "tail_excuse_unscoped_after_duplicate: the report says $(grep -F '"id": "z"' "$T/report")"
    grep -Fx 'objc-compat: deviation: z applies to no tail (not-evaluated)' "$T/err" >/dev/null ||
      fail "tail_excuse_unscoped_after_duplicate: stderr says $(grep -F 'deviation: z ' "$T/err")"
    xrecord "$XH"; printf '%s\tnosuch\t%s\n' "$T/x.json" "$XR" >>"$T/x.list"
    xsweep early
    [ "$rc" = 4 ] && grep -F '"outcome": "not-applied", "reason": "not-evaluated"' "$T/report" >/dev/null &&
      grep -Fx 'objc-compat: deviation: x applies to no tail (not-evaluated)' "$T/err" >/dev/null ||
      fail "tail_excuse_unscoped_after_early_stop: exit $rc, the report says $(grep -F tail-excuse "$T/report"), stderr $(grep -F deviation "$T/err")"
    # spec: src/objc/main.c "objc-api scoped deviations" -- unreached other code refuses the excuse and says how much,
    #       unless the record declares that count, whose statement the report and stderr then carry.
    consumer xunreached -DTAIL_TAINT -DTAIL_T_UNREACHED
    XN=xunreached XS=_tail_f; XU=$(fhash "$T/root/bin/t-xunreached" _tail_f) XL=$(insn "$T/root/bin/t-xunreached" '^leaq')
    xrecord "$XU"; xsweep unreached
    grep -F "\"outcome\": \"not-applied\", \"reason\": \"unreached-other\", \"unreached_other\": 3, \"first_unreached_other\": \"$XL\", \"declared_unreached_other\": 0}" \
      "$T/report" >/dev/null || fail "tail_excuse_unreached_refused: the report says $(grep -F tail-excuse "$T/report")"
    grep -Fx "objc-compat: deviation: x applies to no tail (unreached-other: 3, the first at $XL, where the record declares 0)" "$T/err" >/dev/null ||
      fail "tail_excuse_unreached_refused: stderr says $(grep -F deviation "$T/err")"
    xrecord "$XU" '"unreached_other":{"count":3,"statement":"its reviewer read the three"},'; xsweep unreacheddecl
    grep -F '"outcome": "applied"' "$T/report" | grep -F "\"unreached_other\": 3, \"first_unreached_other\": \"$XL\"" |
      grep -F '"unreached_other_statement": "its reviewer read the three"' >/dev/null ||
      fail "tail_excuse_unreached_declared: the report says $(grep -F tail-excuse "$T/report")"
    grep -F "other 3, the first at $XL, as the record declares: its reviewer read the three; it also proves" "$T/err" >/dev/null ||
      fail "tail_excuse_unreached_declared: stderr says $(grep -F deviation "$T/err")"
    # The report lists each tail only the excused one keeps proven, in address order.
    consumer xchain -DTAIL_XCHAIN
    XN=xchain XS=_tail_xa; xrecord "$(fhash "$T/root/bin/t-xchain" _tail_xa)"; xsweep chain
    xb=$(sym "$T/root/bin/t-xchain" _tail_xb) xf=$(sym "$T/root/bin/t-xchain" _tail_xf)
    grep -F '"record": "tail-excuse"' "$T/report" | grep -F '"outcome": "applied"' |
      grep -F "\"also_proves_count\": 2, \"also_proves\": [{\"function\": \"$xb\", \"start\": \"$(hex "$xb + 1")\"}, {\"function\": \"$xf\", \"start\": \"$(hex "$xf + 1")\"}]}" >/dev/null ||
      fail "tail_excuse_also_proves: the report says $(grep -F tail-excuse "$T/report")"
    grep -F 'objc-compat: deviation: x applies to the tail of _tail_xa ' "$T/err" | grep -F '; it also proves 2 other tails' >/dev/null ||
      fail "tail_excuse_also_proves: stderr says $(grep -F deviation "$T/err")"
  fi
  # Positive control: without the ret the table's jmp is _tail_f's own code.
  consumer fall -DTAIL_FALLTHROUGH; sweep fall
  entered 'tail_fallthrough_counts' "$(hex "$(tf fall) + 7")" 'branches to'
  # Each way in keeps the table code, and its jmp is the first reference into the root the sweep meets.
  for v in JMP_REG:jmpreg:12 LSDA:lsda:8 LEA_OTHER:leaother:8 LEA_OWN:leaown:8 JTABLE:jtable:21 JCC_AFTER:jcc:13 CALL_AFTER:call:13 \
           HIDDEN:hidden:8 REBASE:rebase:8 DESYNC:desync:8; do
    d=${v%%:*} rest=${v#*:}; n=${rest%%:*} off=${rest#*:}
    consumer "$n" "-DTAIL_$d"; sweep "$n"
    entered "tail_${n}_counts (TAIL_$d)" "$(hex "$(tf "$n") + $off")" 'branches to'
  done
  # spec: src/objc/macho-reader.c tails_compute -- candidate tails only disprove: the hidden window into the table is
  #       no finding of its own.
  # hexdigits VA: VA as the report spells an address, without its 0x.
  hexdigits() { hex "$1" | sed 's/^0x//'; }
  grep -F "$(hexdigits "$(tf hidden) + 8")" "$T/out/hidden.json" >/dev/null ||
    fail 'tail_hidden_no_new_finding: positive control: the report does not name the foreign entry at _tail_f + 8 so'
  ! grep -F "$(hexdigits "$(sym "$T/root/bin/t-hidden" _tail_hidden) + 1")" "$T/out/hidden.json" >/dev/null ||
    fail 'tail_hidden_no_new_finding: the report names _tail_hidden'
  consumer sym0 -DTAIL_SYM=0
  consumer sym "-DTAIL_SYM=$(hex "$(tf sym0) + 14")"; sweep sym
  [ "$(tf sym)" = "$(tf sym0)" ] || fail 'tail_symbol_inside_counts: the absolute symbol moved _tail_f'
  entered 'tail_symbol_inside_counts' "$(hex "$(tf sym) + 8")" 'branches to'
  # A function start in the table, its symbol stripped: the bytes past it are _tail_mid's code, swept.
  consumer fstart -DTAIL_FSTART
  "$STRIP" -N _tail_mid "$T/root/bin/t-fstart" -o "$T/root/bin/t-fstart-nosym"
  cp "$T/root/bin/t-fstart.map" "$T/root/bin/t-fstart-nosym.map"
  sweep fstart-nosym
  entered 'tail_function_start_inside_counts' "$(hex "$(tf fstart) + 17")" 'may encode'
  # Without function starts the group is never credited at all; the harness case above shows no tail is proven.
  consumer nofs -Wl,-no_function_starts; sweep nofs
  [ "$rc" = 4 ] || fail "tail_no_function_starts_counts: exit $rc, want 4"
  ! grep '"verdict": "provided"' "$T/report" >/dev/null || fail 'tail_no_function_starts_counts: a member is provided'
fi
passed=1
echo 'PASS: objc-tail-test.sh'
