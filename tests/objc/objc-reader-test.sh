#!/bin/sh
# platform: host-agnostic -- links x86_64 fixtures against the pinned 10.9 SDK, then reads their bytes
# spec: src/objc/macho-reader.c header -- the real reader over real fixture bytes, on
#       either host arch; every unsupported shape is cannot-measure.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
# spec: build/msc.sh -- SHIPYARD_SCRIPTS, where shipyard's fetchers are (CTest passes it; a standalone run finds it).
. "$ROOT/build/msc.sh"
. "$ROOT/tests/lib/toolchain.sh"
FX="$HERE/fixtures"
T=$(mktemp -d "${TMPDIR:-/tmp}/objc-reader-test.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
fail() { echo "FAIL: $*" >&2; [ ! -f "$T/out" ] || tail -20 "$T/out" >&2; exit 1; }

[ -x "${DRYDOCK_OBJC_READER_DRIVER:-}" ] || fail "reader harness: DRYDOCK_OBJC_READER_DRIVER names no built objc-reader-driver"
SDK=$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh" --arch x86_64)
# platform: env -i keeps CPATH and SDKROOT from steering the fixtures away from the pinned SDK.
fxcc() { env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$SDK" -mmacosx-version-min=10.9 -O1 "$@"; }
read_artifact() { rc=0; "$DRYDOCK_OBJC_READER_DRIVER" --artifact "$1" >"$T/out" 2>"$T/err" || rc=$?; }
# spec: src/objc/macho-reader.c "Argument registers" -- read_refs FILE [ARGS...]: as read_artifact, with the reference
#       set's argument-register catalogs loaded, so a call's argument registers are bounded by its declarations.
REF="$ROOT/reference/objc"
read_refs() { rc=0; f=$1; shift; "$DRYDOCK_OBJC_READER_DRIVER" --artifact "$f" --references "$REF" "$@" >"$T/out" 2>"$T/err" || rc=$?; }
# spec: src/objc/macho-reader.c header -- has KIND COL=VALUE...: some evidence row of KIND matches every column (1-based after "evidence").
has() {
  kind=$1; shift
  awk -F '\t' -v kind="$kind" -v want="$*" '
    BEGIN { n = split(want, w, " ") }
    $1 == "evidence" && $2 == kind {
      ok = 1
      for (i = 1; i <= n; i++) { split(w[i], kv, "="); if ($(kv[1] + 1) != kv[2]) ok = 0 }
      if (ok) found = 1
    }
    END { exit !found }' "$T/out" || fail "no $kind evidence with $*"
}
count() { awk -F '\t' -v k="$1" '$1 == "evidence" && $2 == k' "$T/out" | wc -l | tr -d ' '; }
measured() { [ "$rc" = 0 ] && ! grep '^error' "$T/out" >/dev/null || fail "$1: expected measured (exit 0, no errors), got $rc"; }
refused() {
  [ "$rc" = 4 ] || fail "$1: expected cannot-measure exit 4, got $rc"
  grep "^error	$2	" "$T/out" >/dev/null || fail "$1: expected error $2"
}
# spec: src/objc/macho-reader.c header -- Columns: 1 kind 2 slice 3 address 4 target 5 owner 6 method-kind 7 selector 8 name 9 symbol.
OPEN='openURLs:withApplicationAtURL:options:configuration:error:'

# spec: src/objc/macho-reader.c header -- Conventional metadata: class, metaclass, category, selector/class/super references and sends.
# platform: ARC at compile time only. An ARC link below a 10.11 floor makes current clang drivers add
#           libarclite_macosx.a, which current CommandLineTools no longer ship; the 10.9 driver adds none.
#           -lobjc reproduces the runtime link -fobjc-arc implied, so the linked bytes are unchanged.
fxcc -fobjc-arc -c "$FX/conventional.m" -o "$T/conventional.o"
fxcc "$T/conventional.o" -o "$T/conventional" -framework AppKit -framework Foundation -lobjc
read_artifact "$T/conventional"
measured conventional
has class 5=NSObject 8=Probe
has method 5=Probe 6=+ 7=probe
has method 5=Probe 6=- 7=launch:
has method 5=Probe 6=- 7=init
has category 5=NSWorkspace 8=MavergreenProbe
has method 5=NSWorkspace 6=- 7=mavergreenProbe 8=MavergreenProbe
has selref 7="$OPEN"
has classref 8=NSWorkspace
slot=$(awk -F '\t' -v s="$OPEN" '$2 == "selref" && $8 == s {print $4}' "$T/out")
has metadata-use 4="$slot" 8=__objc_selrefs
has metadata-use 8=__objc_superrefs
has dispatch-call 8=objc_msgSendSuper2
has dispatch-call 8=objc_msgSend
! awk -F '\t' '$2 == "method" && $8 == "'"$OPEN"'"' "$T/out" | grep . >/dev/null ||
  fail 'a declared-only later method became an implementation'

# spec: src/objc/macho-reader.c header -- a super send's receiver is the __objc_superrefs slot its objc_super's class
#       field was loaded from; the slot's class reference says class ("-") or metaclass ("+").
super_of_fn() {   # FUNCTION SLOT-KIND CLASS: the super send in FUNCTION names a superrefs slot of CLASS's kind
  r=$(awk -F '\t' -v fn="$1" '$1 == "evidence" && $2 == "dispatch-call" && $9 == "objc_msgSendSuper2" && $11 == fn {print $12}' "$T/out")
  case $r in superref:0x*:"$3") ;; *) fail "super send in $1: receiver '$r', want superref of $3" ;; esac
  slot=$(printf '%s\n' "$r" | cut -d: -f2)
  has classref 3="$slot" 6="$2" 8="$3"
}
fxcc -fno-objc-arc -c "$FX/super-sends.m" -o "$T/super-sends.o"
fxcc "$T/super-sends.o" -o "$T/super-sends" -framework Foundation -lobjc
read_artifact "$T/super-sends"
measured super-sends
super_of_fn '-[SuperChild init]' - SuperChild
super_of_fn '-[SuperChild dealloc]' - SuperChild
super_of_fn '+[SuperChild alloc]' + SuperChild
super_of_fn '-[SuperChild(SuperCat) description]' - SuperChild
# The class field loaded from anywhere but a reference slot is no superref.
fxcc -fno-objc-arc -S "$FX/super-sends.m" -o "$T/super-sends.s"
awk '/^"-\[SuperChild init\]":/ {f=1} f && /[lL]_OBJC_CLASSLIST_SUP_REFS_\$_/ && !done {sub(/[lL]_OBJC_CLASSLIST_SUP_REFS_\$_[^(]*\(%rip\)/, "_fixture_not_a_ref(%rip)"); done=1} {print}' \
  "$T/super-sends.s" > "$T/super-forged.s"
grep -q _fixture_not_a_ref "$T/super-forged.s" || fail 'forged super-sends.s: no superrefs load to replace'
printf '\t.section __DATA,__data\n\t.globl _fixture_not_a_ref\n\t.p2align 3\n_fixture_not_a_ref:\n\t.quad 0\n' >> "$T/super-forged.s"
fxcc -c "$T/super-forged.s" -o "$T/super-forged.o"
fxcc "$T/super-forged.o" -o "$T/super-forged" -framework Foundation -lobjc
read_artifact "$T/super-forged"
measured super-forged
r=$(awk -F '\t' '$1 == "evidence" && $2 == "dispatch-call" && $9 == "objc_msgSendSuper2" && $11 == "-[SuperChild init]" {print $12}' "$T/out")
case $r in unknown:*) ;; *) fail "forged class field: receiver '$r', want unknown" ;; esac
# spec: src/objc/macho-reader.c header, "Frame slots" -- at -Os clang builds an objc_super through a register a lea of
#       [rbp+d] set (Recaulk builds -Os); its class field is the superrefs slot all the same.
fxcc -Os -fno-objc-arc -c "$FX/super-sends.m" -o "$T/super-sends-os.o"
fxcc "$T/super-sends-os.o" -o "$T/super-sends-os" -framework Foundation -lobjc
read_artifact "$T/super-sends-os"
measured super-sends-os
super_of_fn '-[SuperChild init]' - SuperChild
super_of_fn '-[SuperChild dealloc]' - SuperChild
super_of_fn '+[SuperChild alloc]' + SuperChild
super_of_fn '-[SuperChild(SuperCat) description]' - SuperChild

# spec: src/objc/macho-reader.c header, "Bounded frames" -- objc_msgSendSuper given its objc_super's address writes
#       nothing of the frame: self spilled and reloaded after it is still argument 0, and the selectors hoisted before a
#       for-in loop are recovered. spills NAME [AWK]: bridge-spills.m built -Os as Recaulk builds its bridge, its
#       assembly edited by AWK, read with the reference set's declarations.
spills() {
  fxcc -Os -fno-objc-arc -fno-modules ${SPILLS_CFLAGS:-} -S "$FX/bridge-spills.m" -o "$T/$1.s"
  [ -z "${2:-}" ] || { awk "$2" "$T/$1.s" >"$T/$1.e.s" && mv "$T/$1.e.s" "$T/$1.s"; }
  printf '\t.text\n\t.globl _fixture_spills_unknown\n_fixture_spills_unknown:\n\tretq\n' >>"$T/$1.s"
  fxcc -c "$T/$1.s" -o "$T/$1.o" && fxcc "$T/$1.o" -o "$T/$1" -framework AppKit || fail "$1: building bridge-spills"
  read_refs "$T/$1" --declarations; measured "$1"
}
spill_sends() {   # FUNCTION COLUMN: that column of FUNCTION's respondsToSelector: sends, one per line, sorted, distinct
  awk -F '\t' -v fn="$1" -v c="$2" '$1 == "evidence" && $2 == "dispatch-call" && $11 == fn && $13 ~ /:respondsToSelector:$/ {print $c}' "$T/out" | sort -u
}
# AWK after the first spill in attribute_names (self's): SELF_EDIT's lines, with S the spilled slot.
after_self_spill() {
  printf '%s' '/^_fixture_spills_attribute_names:/ {f=1} /^_fixture_spills_action_names:/ {f=0} {print}
    f && !d && /## 8-byte Spill/ { s=$0; sub(/^[^,]*, /, "", s); sub(/[ \t]*##.*/, "", s); d=1; '"$1"' }'
}
spills spills
[ "$(spill_sends _fixture_spills_attribute_names 12)" = 'argument:0x0:-' ] ||
  fail "bridge-spills: self's guard sends after the super send have receivers '$(spill_sends _fixture_spills_attribute_names 12 | tr '\n' ' ')', want argument 0"
got=$(spill_sends _fixture_spills_action_names 14 | sed 's/^selref:0x[0-9a-f]*://' | sort | tr '\n' ' ')
[ "$got" = 'fixturePerformCancel fixturePerformConfirm fixturePerformDecrement fixturePerformDelete fixturePerformIncrement fixturePerformPick fixturePerformPress fixturePerformRaise ' ] ||
  fail "bridge-spills: the for-in body's guards ask '$got', want the eight perform selectors"
[ "$(spill_sends _fixture_spills_action_names 12)" = 'argument:0x0:-' ] || fail "bridge-spills: the for-in body's guards are not sent to self"
spills spills-over "$(after_self_spill 'print "\ttestq\t%rax, %rax\n\tjns\tLfx_keep\n\tmovq\t%rax, " s "\nLfx_keep:"')"
grep -F 'Lfx_keep' "$T/spills-over.s" >/dev/null || fail 'bridge-spills: no self spill to overwrite'
! spill_sends _fixture_spills_attribute_names 12 | grep '^argument' >/dev/null ||
  fail 'bridge-spills: the self slot written on one path before its reload is still argument 0'
spills spills-escape "$(after_self_spill 'print "\tleaq\t" s ", %rdi\n\tcallq\t_fixture_spills_unknown"')"
grep -F 'callq	_fixture_spills_unknown' "$T/spills-escape.s" >/dev/null || fail 'bridge-spills: no self spill to escape'
! spill_sends _fixture_spills_attribute_names 12 | grep '^argument' >/dev/null ||
  fail "bridge-spills: the self slot whose address went to an unknown callee is still argument 0"
# spec: src/objc/macho-reader.c header, "Bounded frames"; src/objc/reference.c "what a struct-returning send writes" --
#       objc_msgSend_stret writes its result buffer and nothing else of the frame, as far as the largest result every
#       method of its selector returns in memory. Recaulk's bridge reloads self from its slot after such a send; the
#       fixture's compiler keeps it in a register, so the reload is put back after the call.
after_stret() {
  printf '%s' '/^_fixture_spills_frame_names:/ {f=1} /^_fixture_spills_note:/ {f=0} {print}
    f && !d && /## 8-byte Spill/ { s=$0; sub(/^[^,]*, /, "", s); sub(/[ \t]*##.*/, "", s); d=1 }
    f && d && /callq[ \t]*_objc_msgSend_stret/ { print "\tmovq\t" s ", %r14\t## fixture reload" }'
}
spills spills-stret "$(after_stret)"
grep -F '## fixture reload' "$T/spills-stret.s" >/dev/null || fail 'bridge-spills: no stret send in frame_names to reload self after'
[ "$(spill_sends _fixture_spills_frame_names 12)" = 'argument:0x0:-' ] ||
  fail "bridge-spills: self reloaded after a struct-returning send is '$(spill_sends _fixture_spills_frame_names 12 | tr '\n' ' ')', want argument 0"
SPILLS_CFLAGS=-DFIXTURE_FRAME=fixtureBounds spills spills-stret-mixed "$(after_stret)"
grep -F '## fixture reload' "$T/spills-stret-mixed.s" >/dev/null || fail 'bridge-spills: no mixed stret send to reload self after'
[ "$(spill_sends _fixture_spills_frame_names 12)" != 'argument:0x0:-' ] ||
  fail 'bridge-spills: a struct-returning send whose selector some class returns in registers left self argument 0'
# spec: src/objc/reference.c objc_rely_selector_result -- a shipped image's fixtureFrame, read after the code, returns
#       in a register, so the send that relied on the artifact's 32-byte bound is cannot-measure there, once.
fxcc -dynamiclib "$FX/stret-shipped.m" -o "$T/stret-shipped.dylib" -lobjc || fail 'stret-shipped: build'
read_refs "$T/spills-stret" --declarations --shipped "$T/stret-shipped.dylib"
refused 'bridge-spills, shipped register result' struct-result-unbounded
stret_at=$("$OTOOL" -tV "$T/spills-stret" | awk '/^_fixture_spills_frame_names:/ {f=1; next} /^_/ {f=0}
  f && /callq[ \t].*_objc_msgSend_stret$/ {print "0x" $1; exit}' | sed 's/^0x0*/0x/')
awk -F '\t' -v a="$stret_at" '$1 == "error" && $2 == "struct-result-unbounded" && $4 == a &&
  $5 == "struct-returning send of fixtureFrame: a method read after this send returns more, or not in memory"' "$T/out" |
  grep . >/dev/null || fail "bridge-spills, shipped register result: no reliance error at the stret send $stret_at"
[ "$(grep -c '^error	' "$T/out")" = 1 ] || fail "bridge-spills, shipped register result: $(grep -c '^error	' "$T/out") errors, want 1"

# spec: src/objc/macho-reader.c header -- objc2 0.6: caches named by their v0 statics, literals from the fetch site, real consumers.
fxcc "$FX/objc2-pattern.c" -o "$T/objc2" -lobjc -Wl,-U,_objc_alloc -Wl,-U,_NSSelectorFromString -Wl,-U,_fixture_nsstring
read_artifact "$T/objc2"
measured objc2
has sel-cache 7="$OPEN"
cache=$(awk -F '\t' -v s="$OPEN" '$2 == "sel-cache" && $8 == s {print $4}' "$T/out")
has cache-fetch 4="$cache" 7="$OPEN"
has cache-use 4="$cache"
has sel-cache 7=sharedWorkspace
has class-cache 8=NSWorkspace
has sel-cache 7=stringWithUTF8String:
has sel-cache 7=errorWithDomain:code:userInfo:
has sel-register 7=stringWithUTF8String: 8=objc2::runtime::Sel::register_unchecked
has sel-register 7=isVoiceOverEnabled 8=NSSelectorFromString
has class-lookup 5=NSString 8=objc_getClass
has dispatch-call 8=objc_alloc
[ "$(count sel-cache)" = 4 ] && [ "$(count class-cache)" = 1 ] || fail 'cache statics miscounted'
[ "$(count dispatch-call)" -ge 4 ] || fail 'objc_msgSend sends lost'
awk -F '\t' '$2 == "sel-cache" && $8 == "-"' "$T/out" | grep . >/dev/null && fail 'a cache without its selector'
grep -F 'accessibilityDisplayShouldReduceMotion' "$T/out" >/dev/null && fail 'incidental prose became a producer'
grep -F 'isVoiceOverEnabledNSString' "$T/out" >/dev/null && fail 'packed bytes read past their length'

# spec: src/objc/macho-reader.c header -- Dispatch operands: columns 10 function, 11 receiver, 12 selector, 13 first argument, each "form:0xref:text".
send() {
  awk -F '\t' -v fn="$1" -v r="$2" -v s="$3" -v g="${4:-*}" '
    function norm(v,   i, rest) { i = index(v, ":"); rest = substr(v, i + 1); return substr(v, 1, i - 1) ":" substr(rest, index(rest, ":") + 1) }
    $1 == "evidence" && $2 == "dispatch-call" && $11 == fn && norm($12) == r && norm($13) == s && (g == "*" || norm($14) == g) {found = 1}
    END { exit !found }' "$T/out" || fail "no send in $1 with $2 $3 ${4:-}"
}
sends_of() { awk -F '\t' -v s="$1" '$1 == "evidence" && $2 == "dispatch-call" { i = index($13, ":"); r = substr($13, i + 1); if (substr($13, 1, i - 1) ":" substr(r, index(r, ":") + 1) == s) print }' "$T/out"; }
closure_fixture() {
  fxcc -DOPEN_FORM="$1" "$FX/closure.c" -o "$2" -lobjc -Wl,-U,_objc_alloc -Wl,-U,_NSSelectorFromString -Wl,-U,_fixture_nsstring \
    -Wl,-U,_fixture_use -Wl,-U,_objc_retainAutoreleasedReturnValue -Wl,-U,_objc_release
}
closure_fixture 0 "$T/closure"
read_artifact "$T/closure"
measured closure
send _voiceover_guarded class-cache:NSWorkspace sel-cache:sharedWorkspace
send _voiceover_guarded result:- sel-cache:respondsToSelector: sel-nsstring:isVoiceOverEnabled
send _voiceover_guarded result:- sel-cache:isVoiceOverEnabled
send _voiceover_unguarded result:- sel-cache:isVoiceOverEnabled
[ "$(sends_of sel-cache:isVoiceOverEnabled | cut -f4 | sort -u | wc -l | tr -d ' ')" = 2 ] ||
  fail 'a second caller of a shared selector cache did not get its own dispatch site'
send _empty_options class-cache:NSDictionary sel-cache:new
[ "$(sends_of sel-cache:new | wc -l | tr -d ' ')" = 1 ] && [ -z "$(sends_of sel-cache:init)" ] ||
  fail 'a compared-only selector cache (new_fail/init_fail) became a send'
awk -F '\t' '$2 == "cache-use" && $11 == "_is_plain_init"' "$T/out" | grep . >/dev/null || fail 'the compared init cache use vanished'
send _enumerate_items class-cache:NSPasteboard sel-cache:generalPasteboard
send _enumerate_items result:- sel-cache:pasteboardItems
send _enumerate_items result:- sel-cache:countByEnumeratingWithState:objects:count:
send _string_from class-cache:NSString none:-
send _string_from result:- sel-cache:initWithBytes:length:encoding:
send _null_error class-literal:NSString sel-cache:stringWithUTF8String:
send _null_error class-literal:NSError sel-cache:errorWithDomain:code:userInfo:
send _class_description class-cache:NSDictionary sel-cache:description
send _items_of argument:- sel-cache:pasteboardItems
# platform: the open forms are still measured inventories; their unknowns are operands, not errors.
for form in 3:_iter_next:unknown:-:sel-cache:countByEnumeratingWithState:objects:count: 4:_computed_send:argument:-:argument:- \
            5:_escaped_spill:unknown:-:sel-cache:description; do
  n=${form%%:*}; rest=${form#*:}; fn=${rest%%:*}; rest=${rest#*:}
  recv=${rest%%:*}:$(printf '%s' "${rest#*:}" | cut -d: -f1); sel=$(printf '%s' "${rest#*:}" | cut -d: -f2-)
  closure_fixture "$n" "$T/open$n"
  read_artifact "$T/open$n"
  measured "open form $n"
  send "$fn" "$recv" "$sel"
done

# spec: src/objc/macho-reader.c header -- A measured image without Objective-C: success with no observations at all.
fxcc "$FX/plain.c" -o "$T/plain"
read_artifact "$T/plain"
measured plain
grep '^evidence' "$T/out" >/dev/null && fail 'plain C image invented Objective-C evidence'

# spec: src/objc/macho-reader.c header -- The x86_64 slice of a fat file reads exactly like the thin image.
"$LIPO" -create "$T/objc2" -output "$T/fat"
read_artifact "$T/fat"
measured fat
grep '^evidence' "$T/out" >"$T/fat.ev"
"$DRYDOCK_OBJC_READER_DRIVER" --artifact "$T/objc2" | grep '^evidence' >"$T/thin.ev"
cmp -s "$T/fat.ev" "$T/thin.ev" || fail 'fat x86_64 slice reads differently from the thin image'

# spec: src/objc/macho-reader.c header -- Unsupported shapes are cannot-measure, never an empty success.
head -c 4096 "$T/conventional" >"$T/truncated"
read_artifact "$T/truncated"; refused truncated malformed-macho
printf 'not a Mach-O\n' >"$T/text"
read_artifact "$T/text"; refused text malformed-macho
read_artifact "$T/missing"; refused missing unreadable-artifact
read_artifact "$T"; refused directory unreadable-artifact
# platform: rewrite the one fat_arch cputype to arm64 (0x0100000c, big-endian at offset 8):
#           a universal file with no x86_64 slice has nothing this reader may measure.
cp "$T/fat" "$T/noslice"
printf '\001\000\000\014' | dd of="$T/noslice" bs=1 seek=8 conv=notrunc 2>/dev/null
read_artifact "$T/noslice"; refused noslice no-x86_64-slice
cp "$T/objc2" "$T/stripped"; chmod u+w "$T/stripped"; "$STRIP" "$T/stripped"
read_artifact "$T/stripped"; refused stripped computed-selector-producer
# spec: src/objc/macho-reader.c header -- a call that makes a class at run time (objc_allocateClassPair) is runtime-class-creation.
for form in 1:computed-selector-producer 2:computed-class-producer 3:runtime-imp-lookup \
            4:indirect-objc-entry 5:computed-selector-producer 6:runtime-class-creation; do
  n=${form%%:*}
  fxcc -DFORM="$n" "$FX/unsupported.c" -o "$T/unsupported$n" -lobjc -Wl,-U,_NSSelectorFromString
  read_artifact "$T/unsupported$n"; refused "unsupported form $n" "${form#*:}"
done
# spec: src/objc/macho-reader.c ROLES -- the property, associated-object and introspection functions compiled
#       Objective-C calls send no message an NSObject does not answer: measured, no unclassified import.
fxcc -c "$FX/props.m" -o "$T/props.o"
fxcc "$T/props.o" -o "$T/props" -framework Foundation -lobjc
for f in objc_getProperty objc_setProperty objc_setProperty_atomic objc_setProperty_nonatomic objc_setProperty_atomic_copy \
         objc_setProperty_nonatomic_copy objc_getAssociatedObject objc_setAssociatedObject objc_removeAssociatedObjects \
         class_respondsToSelector protocol_getMethodDescription class_getInstanceVariable class_getIvarLayout \
         property_copyAttributeList class_getInstanceMethod class_getClassMethod ivar_getOffset \
         objc_getProtocol protocol_getName class_conformsToProtocol object_getIvar object_setIvar ivar_getName \
         class_getInstanceSize objc_constructInstance objc_disposeClassPair; do
  "$NM" -u "$T/props" | grep -qx "_$f" || fail "props: does not import $f"
done
read_artifact "$T/props"
grep '^error	unclassified-objc-runtime-import	' "$T/out" >/dev/null && fail 'props: a classified runtime import is unclassified'
measured props
# spec: src/objc/macho-reader.c ROLES -- replacing a method's implementation is runtime-method-swizzle; adding a
#       protocol, ivar or property to a class, or initializing a class pair, is runtime-class-creation; class_addMethod
#       stays a method registration provider.c must attest.
for form in 1:_method_setImplementation:runtime-method-swizzle 2:_method_exchangeImplementations:runtime-method-swizzle \
            3:_class_replaceMethod:runtime-method-swizzle 4:_class_addProtocol:runtime-class-creation \
            5:_class_addIvar:runtime-class-creation 6:_class_addProperty:runtime-class-creation \
            7:_objc_initializeClassPair:runtime-class-creation; do
  n=${form%%:*}; rest=${form#*:}; sym=${rest%%:*}; code=${rest#*:}
  fxcc -DFORM="$n" "$FX/swizzle.m" -o "$T/swizzle$n" -framework Foundation -lobjc
  read_artifact "$T/swizzle$n"; refused "swizzle form $n" "$code"
  grep "^error	$code	.*	$sym: " "$T/out" >/dev/null || fail "swizzle form $n: $code does not name $sym"
  grep '^error	unclassified-objc-runtime-import	' "$T/out" >/dev/null && fail "swizzle form $n: still unclassified"
done
fxcc -DFORM=8 "$FX/swizzle.m" -o "$T/swizzle8" -framework Foundation -lobjc
read_artifact "$T/swizzle8"
measured 'swizzle form 8 (class_addMethod)'
has method-registration 8=class_addMethod
# spec: src/objc/macho-reader.c ROLES -- method_getImplementation and class_getMethodImplementation[_stret] answer an
#       IMP whose call is a send this reader cannot see: runtime-imp-lookup.
for form in 1:_method_getImplementation 2:_class_getMethodImplementation 3:_class_getMethodImplementation_stret; do
  n=${form%%:*}; sym=${form#*:}
  fxcc -DFORM="$n" "$FX/imp-lookup.c" -o "$T/implookup$n" -lobjc
  read_artifact "$T/implookup$n"; refused "imp lookup form $n" runtime-imp-lookup
  grep "^error	runtime-imp-lookup	.*	$sym: the implementation it returns may be called directly" "$T/out" >/dev/null ||
    fail "imp lookup form $n: runtime-imp-lookup does not name $sym"
  grep '^error	unclassified-objc-runtime-import	' "$T/out" >/dev/null && fail "imp lookup form $n: still unclassified"
done
# spec: src/objc/macho-reader.c role_of -- a libobjc import outside the table is still refused.
fxcc "$FX/unlisted-runtime.S" -o "$T/unlisted" -lobjc -Wl,-U,_objc_setHook_getClass
read_artifact "$T/unlisted"; refused 'an unlisted runtime import' unclassified-objc-runtime-import
grep '^error	unclassified-objc-runtime-import	.*	_objc_setHook_getClass$' "$T/out" >/dev/null ||
  fail 'an unlisted runtime import: not named'

# spec: src/objc/macho-reader.c ROLES -- NSPointFromString, NSRectFromString, NSSizeFromString and NSRangeFromString
#       are plain C (NSGeometry.h, NSRange.h): measured, never unclassified. Any other NS*FromString is still refused.
fxcc "$FX/geometry-from-string.S" -o "$T/geometry" -framework Foundation
"$NM" -u "$T/geometry" | grep -c 'FromString' | grep -qx 4 || fail 'geometry-from-string: does not import the four'
read_artifact "$T/geometry"
measured 'geometry-from-string'
[ "$(grep -c '^error	unclassified-objc-runtime-import' "$T/out")" = 0 ] || fail 'geometry-from-string: unclassified'
fxcc "$FX/unlisted-fromstring.S" -o "$T/unlisted-fs" -framework Foundation -Wl,-U,_NSWidgetFromString
read_artifact "$T/unlisted-fs"; refused 'an unlisted NS*FromString' unclassified-objc-runtime-import
grep '^error	unclassified-objc-runtime-import	.*	_NSWidgetFromString$' "$T/out" >/dev/null ||
  fail 'an unlisted NS*FromString: not named'

# spec: src/objc/macho-reader.c ROLES -- objc_loadWeak (objc4-551.1: objc_loadWeakRetained then objc_autorelease) is memory, not refused.
fxcc "$FX/loadweak.S" -o "$T/loadweak" -lobjc
"$NM" -u "$T/loadweak" | grep -qx _objc_loadWeak || fail 'loadweak: does not import _objc_loadWeak'
read_artifact "$T/loadweak"
[ "$rc" = 0 ] || fail "loadweak: exit $rc"
grep '^error	' "$T/out" >/dev/null && fail 'loadweak: refused'

# spec: src/objc/macho-reader.c header -- A GOT-loaded entry point held in a register and only ever called through
#       (modern -Os codegen: tests/objc/fixtures/hoisted-entry.S), past pushes of immediates or the flags and instructions
#       that write other registers, copied to a register only jumped through, past a
#       call that never returns, or spilled to a frame slot no escaped frame address reaches and reloaded only to be called
#       through (clang -O0), is followed, each call its own send. A copy passed as an argument, a path where it holds
#       something else, a slot whose address escapes, that another path overwrites or that is read some other way, or a
#       store to a global or through another register, or an instruction that reads it to write it (rep stos, xchg),
#       is cannot-measure.
for n in 0 1 10 12 13 17 23 25; do
  fxcc -DFORM="$n" "$FX/hoisted-entry.S" -o "$T/hoisted$n" -lobjc
  read_artifact "$T/hoisted$n"
  measured "hoisted entry point form $n"
  [ "$(count dispatch-call)" = 5 ] || fail "hoisted entry point form $n: $(count dispatch-call) sends, want 5"
  send _main classref:NSObject selref:description
  send _main classref:NSObject selref:hash
  [ "$(awk -F '\t' '$2 == "dispatch-call" {print $4}' "$T/out" | sort -u | wc -l | tr -d ' ')" = 5 ] || fail "hoisted entry point form $n: sends share a site"
done
for n in 2 3 4 5 6 7 8 9 11 14 15 16 18 19 20 21 22 24 26 27; do
  fxcc -DFORM="$n" "$FX/hoisted-entry.S" -o "$T/hoisted$n" -lobjc
  read_artifact "$T/hoisted$n"; refused "hoisted entry point form $n" indirect-objc-entry
done
# spec: src/objc/macho-reader.c may_write -- an instruction that overwrites the register holding the entry point
#       leaves no send through it after: FORM 0's five (and FORM 16's call before the xchg), never one more. Pop
#       through 8F (FORM 17) and leave (FORM 23) do not read it, so they are measured in the loop above.
for form in 14:rcx:5 16:r13:6 18:rax:5 19:rax:5 20:rsi:5 21:rdi:5 22:rdi:5 24:rax:5; do
  n=${form%%:*}; reg=${form#*:}; want=${reg#*:}; reg=${reg%%:*}
  read_artifact "$T/hoisted$n"
  [ "$(count dispatch-call)" = "$want" ] || fail "hoisted entry point form $n: $(count dispatch-call) sends, want $want"
  [ "$(grep -c '^error	' "$T/out")" = 1 ] || fail "hoisted entry point form $n: want exactly one refusal"
  grep "^error	indirect-objc-entry	.*	objc entry point in $reg is read other than to call through it (a spill, a copy or an escape)\$" "$T/out" >/dev/null ||
    fail "hoisted entry point form $n: the read of $reg is not named"
done
# spec: src/objc/macho-reader.c transfer -- an instruction may_write does not classify (cpuid), or says only may write
#       any register (crc32, vpmovmskb), leaves what the register holds unknown, not cleared: the next call through
#       it is refused, not lost.
for form in 15:cpuid 26:crc32 27:vpmovmskb; do
  n=${form%%:*}
  read_artifact "$T/hoisted$n"
  grep '^error	indirect-objc-entry	.*	objc entry point in r12 is called through ' "$T/out" >/dev/null ||
    fail "hoisted entry point form $n: the call through r12 after ${form#*:} is not named"
done
# spec: src/objc/macho-reader.c entry_escapes -- a store to a global names the address it is stored to.
read_artifact "$T/hoisted7"
g=$(printf '0x%x' "$((0x$("$NM" "$T/hoisted7" | awk '$3 == "_hoisted_global" {print $1}')))")
grep "^error	indirect-objc-entry	.*	objc entry point in r12 is read other than to call through it (a spill, a copy or an escape): stored to memory at $g\$" "$T/out" >/dev/null ||
  fail "hoisted entry point form 7: the store to the global at $g is not named"
read_artifact "$T/hoisted8"
grep '^error	indirect-objc-entry	.*	objc entry point in r12 is read other than to call through it (a spill, a copy or an escape)$' "$T/out" >/dev/null ||
  fail 'hoisted entry point form 8: a store through a register is not refused as before'

# spec: src/objc/macho-reader.c scan_function, may_write -- a CachedSel::fetch whose cache argument is one cache static on every
#       path is a fetch site, however far back its lea is (rustc hoists it out of a loop: tests/objc/fixtures/hoisted-cache.S),
#       and `xchg reg, mem` writes only reg. A register exchanged, overwritten on one path, or two caches merging is not.
for n in 0 1 2 3 4 5 6 7; do
  fxcc -DFORM="$n" "$FX/hoisted-cache.S" -o "$T/hcache$n" -lobjc -Wl,-U,_fixture_next -Wl,-U,_fixture_string
done
for n in 0 1 2; do
  read_artifact "$T/hcache$n"; measured "hoisted cache form $n"
  has cache-fetch 7=isEqual: 9=__RNvNvNtNtNtCs2WYrep5oUp8_5objc27runtime8nsobject16NSObjectProtocol7isEqual10CACHED_SEL
  [ "$(count cache-fetch)" = 1 ] || fail "hoisted cache form $n: $(count cache-fetch) fetch sites, want 1"
done
for n in 3 4 5 6 7; do
  read_artifact "$T/hcache$n"; refused "hoisted cache form $n" unrecognized-fetch-site
done
# spec: src/objc/macho-reader.c base_disp_reg -- a SIB byte with no index (r12 and rsp bases always take one) addresses
#       base + disp, as no SIB byte does: a cache's selector is loaded, and a store into a cache is checked, through it
#       (tests/objc/fixtures/sib-cache.S). A real index is not followed.
for n in 0 1 2 3 4 5; do
  fxcc -DFORM="$n" "$FX/sib-cache.S" -o "$T/sib$n" -lobjc
done
sib_sel() { awk -F '\t' '$1 == "evidence" && $2 == "dispatch-call" && $11 == "_is_equal" { i = index($13, ":"); r = substr($13, i + 1); print substr($13, 1, i - 1) ":" substr(r, index(r, ":") + 1) }' "$T/out"; }
read_artifact "$T/sib0"; measured 'sib cache form 0'
[ "$(sib_sel)" = sel-cache:isEqual: ] || fail "sib cache form 0: the send's selector is $(sib_sel), want sel-cache:isEqual:"
read_artifact "$T/sib1"; measured 'sib cache form 1'
[ "$(sib_sel)" = unknown:- ] || fail "sib cache form 1: an indexed load gave the send's selector $(sib_sel)"
for n in 2 3; do
  read_artifact "$T/sib$n"; refused "sib cache form $n" unrecognized-cache-store
done
for n in 4 5; do
  read_artifact "$T/sib$n"; measured "sib cache form $n"
  has cache-fetch 7=isEqual: 9=__RNvNvNtNtNtCs2WYrep5oUp8_5objc27runtime8nsobject16NSObjectProtocol7isEqual10CACHED_SEL
  [ "$(sib_sel | sort -u)" = sel-cache:isEqual: ] || fail "sib cache form $n: the send's selector is $(sib_sel | tr '\n' ' '), want sel-cache:isEqual:"
done
# spec: src/objc/macho-reader.c enumeration_call, sel_kept -- objc2's countByEnumeratingWithState:objects:count: (its
#       CACHED_SEL fetched with that literal in the same function) writes only its state and object buffers, when both are
#       known frame addresses and the count an immediate: any slot outside them survives it, and survives another callee
#       given a frame address above it (tests/objc/fixtures/enum-slot.S). A slot inside, an unknown count, an escape at
#       or below the slot, or another selector keeps every exposed slot dying.
for n in 0 1 2 3 4 5 6; do
  fxcc -DFORM="$n" "$FX/enum-slot.S" -o "$T/enum$n" -framework Foundation -lobjc -Wl,-U,_fixture_use
done
enum_recv() { awk -F '\t' '$1 == "evidence" && $2 == "dispatch-call" && $11 == "_enumerate" && $13 !~ /:array$/ { split($12, v, ":"); print v[1] }' "$T/out" | sort -u; }
for n in 0 4; do
  read_artifact "$T/enum$n"; measured "enumeration slot form $n"
  [ "$(enum_recv)" = result ] || fail "enumeration slot form $n: the loop send's receiver is $(enum_recv), want the spilled result"
done
for n in 1 2 3 5 6; do
  read_artifact "$T/enum$n"; measured "enumeration slot form $n"
  [ "$(enum_recv)" = unknown ] || fail "enumeration slot form $n: the loop send's receiver is $(enum_recv), want unknown"
done

# spec: src/objc/macho-reader.c scan_function -- a weak import's check, `cmpq $0, GOT(_objc_readClassPair)` (libarclite in
#       upstream iTerm2 3.0.15: tests/objc/fixtures/weak-import-check.S), writes only the flags: measured. Any other
#       read of the slot but a load is still "address taken".
for n in 0 1; do
  fxcc --no-default-config --target=x86_64-apple-macos10.9 -fuse-ld=lld -DFORM="$n" "$FX/weak-import-check.S" -o "$T/weak$n" -lobjc -Wl,-U,_objc_readClassPair
done
read_artifact "$T/weak0"; measured 'weak import check'
[ "$(count dispatch-call)" = 1 ] || fail "weak import check: $(count dispatch-call) sends, want 1"
read_artifact "$T/weak1"; refused 'weak import check, an add' indirect-objc-entry
grep '^error	indirect-objc-entry	.*	_objc_readClassPair address taken$' "$T/out" >/dev/null || fail 'weak import check, an add: not address taken'
# spec: src/objc/macho-reader.c "Argument registers" -- bounded, isEqual:'s one parameter is rdx: still passed.
for n in 2 9; do
  read_refs "$T/hoisted$n"; refused "hoisted entry point form $n, bounded" indirect-objc-entry
  grep '^error	indirect-objc-entry	.*objc entry point in rdx is passed as an argument$' "$T/out" >/dev/null ||
    fail "hoisted entry point form $n, bounded: rdx is not passed to isEqual:"
done
# spec: src/objc/macho-reader.c header -- A landing pad the function's LSDA lists starts with the callee-saved registers,
#       frame slots and escapes of every call its call-site ranges cover (clang -O2 @try/@catch:
#       tests/objc/fixtures/landing-pad-entry.S), in both call-site encodings: an entry point held across the throwing
#       call is followed into the pad and where the pad rejoins; another value at that call, or a copy passed as an
#       argument in the pad, is cannot-measure.
for e in 1 3; do
  for n in 0 1; do
    fxcc -DFORM="$n" -DCSENC="$e" "$FX/landing-pad-entry.S" -o "$T/pad$e$n" -lobjc
    read_artifact "$T/pad$e$n"
    measured "landing pad form $n, call-site encoding $e"
    [ "$(count dispatch-call)" = 3 ] || fail "landing pad form $n, call-site encoding $e: $(count dispatch-call) sends, want 3"
    [ "$(sends_of selref:description | wc -l | tr -d ' ')" = 2 ] || fail "landing pad form $n, call-site encoding $e: the pad's own send is missing"
    send _main classref:NSObject selref:hash
  done
  for n in 2 3; do
    fxcc -DFORM="$n" -DCSENC="$e" "$FX/landing-pad-entry.S" -o "$T/pad$e$n" -lobjc
    read_artifact "$T/pad$e$n"; refused "landing pad form $n, call-site encoding $e" indirect-objc-entry
  done
  read_refs "$T/pad${e}3"; refused "landing pad form 3, call-site encoding $e, bounded" indirect-objc-entry
  grep '^error	indirect-objc-entry	.*objc entry point in rdx is passed as an argument$' "$T/out" >/dev/null ||
    fail "landing pad form 3, call-site encoding $e, bounded: rdx is not passed to isEqual:"
done

# spec: src/objc/macho-reader.c header, "Argument registers" -- at a send whose selector the reader knows, only the
#       first objc_selector_gprs of rdi, rsi, rdx, rcx, r8 and r9 are arguments (a _stret send's hidden result pointer
#       shifts them); at a direct call to a C function the floor catalog knows, only its parameter registers. An entry
#       point copied into a register no call reads is followed: Alacritty's -[RecaulkTabPSMTabBarControl setDelegate:]
#       keeps objc_msgSend in rcx across a respondsToSelector: send (tests/objc/fixtures/entry-copy.S). Each twin that
#       leaves it where the call may read it is cannot-measure at that call (entry-escape.S, entry-escape.m).
# platform: the same clang22 as fxcc, without its -O1: the reference and receipt pins are one version.
cc22() { env -i PATH=/usr/bin:/bin "$CC" -arch x86_64 -isysroot "$SDK" -mmacosx-version-min=10.9 "$@"; }
# spec: tests/objc/fixtures/entry-copy.m header -- the pinned clang22 reloads the GOT slot per block: measured either way.
for o in Os O3; do
  cc22 "-$o" "$FX/entry-copy.m" -o "$T/entry-copy-$o" -framework AppKit -framework Foundation
  read_refs "$T/entry-copy-$o"; measured "entry-copy.m -$o"
done
art="$T/entry-copy"
cc22 "$FX/entry-copy.S" -o "$art" -framework AppKit -framework Foundation -lobjc
read_refs "$art"
measured 'entry-copy'
[ "$(awk -F '\t' '$2 == "dispatch-call" && $11 == "_set_delegate"' "$T/out" | wc -l | tr -d ' ')" = 9 ] ||
  fail "entry-copy: $(awk -F '\t' '$2 == "dispatch-call" && $11 == "_set_delegate"' "$T/out" | wc -l | tr -d ' ') sends in _set_delegate, want 9"
send _set_delegate result:- selref:respondsToSelector: selref:allowedDraggedTypesForTabView:
send _responds classref:NSMutableArray selref:respondsToSelector: selref:allowedDraggedTypesForTabView:
# spec: src/objc/macho-reader.c "Argument registers" -- site FUNCTION TEXT: the address of the first instruction of
#       FUNCTION in $art whose otool line contains TEXT (otool -tV: a label line has no tab, an instruction line does).
site() {
  "$OTOOL" -tV "$art" | awk -v f="$1:" -v p="$2" '$0 == f { on = 1; next } on && !/\t/ { exit } on && index($0, p) { print $1; exit }' |
    { read -r hex && printf '0x%x' "$((0x$hex))"; }
}
# spec: src/objc/macho-reader.c "Argument registers" -- passed_at FUNCTION TEXT [WHY]: an indirect-objc-entry error naming rcx at
#       that site, its detail ending ": WHY" when a send's bound is unknown for that reason.
passed_at() {
  ps=$(site "$1" "$2") || fail "$art: no '$2' in $1"
  awk -F '\t' -v a="$ps" -v w="${3:+: $3}" '$1 == "error" && $2 == "indirect-objc-entry" && $4 == a && $5 == "objc entry point in rcx is passed as an argument" w' "$T/out" |
    grep . >/dev/null || fail "$art: $1 is not refused at its call $ps${3:+ with \"$3\"}"
}
art="$T/entry-escape"
cc22 "$FX/entry-escape.S" -o "$art" -framework Foundation -lobjc
read_refs "$art"
refused 'entry-escape' indirect-objc-entry
# spec: src/objc/macho-reader.c call_arg_regs -- an unbounded send names why: no declaration, a variadic one, or one whose
#       argument registers it does not count (over six, or a type it cannot classify).
passed_at _unknown_colon '*%rbx' 'no declaration of zzNoSuchSelector: was known when this send was read'
passed_at _format '*%rbx' 'a declaration of stringWithFormat: is variadic'
passed_at _uncounted '*%rbx' 'a declaration of initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:colorSpaceName:bitmapFormat:bytesPerRow:bitsPerPixel: takes more than six argument registers'
passed_at _stret_shift '*%rbx'
passed_at _c_noreturn_params ___assert_rtn
[ "$(grep -c '^error	indirect-objc-entry	' "$T/out")" = 5 ] || fail "entry-escape: $(grep -c '^error	indirect-objc-entry	' "$T/out") refusals, want one per twin"
# spec: src/objc/x86.c objc_x86_decode -- VEX.R/X/B name r8-r15 as REX does (tests/objc/fixtures/entry-vex-regs.S).
art="$T/entry-vex-regs"
cc22 "$FX/entry-vex-regs.S" -o "$art" -lobjc
read_refs "$art"
refused 'entry-vex-regs' indirect-objc-entry
a=$("$NM" "$art" | awk '$3 == "_base_r15" { print $1 }')
[ -n "$a" ] || fail 'entry-vex-regs: no symbol _base_r15'
a=$(printf '0x%x' "$((0x$a + 7))")
awk -F '\t' -v a="$a" '$1 == "error" && $2 == "indirect-objc-entry" && $4 == a &&
  $5 == "objc entry point in r15 is read other than to call through it (a spill, a copy or an escape)"' "$T/out" |
  grep . >/dev/null || fail "entry-vex-regs: _base_r15 is not refused at $a as a read of r15"
a=$("$NM" "$art" | awk '$3 == "_index_r15" { print $1 }')
[ -n "$a" ] || fail 'entry-vex-regs: no symbol _index_r15'
a=$(printf '0x%x' "$((0x$a + 7))")
awk -F '\t' -v a="$a" '$1 == "error" && $2 == "indirect-objc-entry" && $4 == a &&
  $5 == "objc entry point in r15 is read other than to call through it (a spill, a copy or an escape)"' "$T/out" |
  grep . >/dev/null || fail "entry-vex-regs: _index_r15 is not refused at $a as a read of r15"
[ "$(grep -c '^error	indirect-objc-entry	' "$T/out")" = 2 ] || fail "entry-vex-regs: $(grep -c '^error	indirect-objc-entry	' "$T/out") refusals, want 2 (_base_rdi is no read of rdi)"
# spec: src/objc/x86.c objc_x86_gpr_reads -- an entry point read by adcx/adox, a VEX move or conversion from a GPR, or a movbe store
#       is read other than to call through it (tests/objc/fixtures/entry-gpr-reads.S; each reader is at its function + 7).
art="$T/entry-gpr-reads"
cc22 "$FX/entry-gpr-reads.S" -o "$art" -lobjc
read_refs "$art"
refused 'entry-gpr-reads' indirect-objc-entry
for fn in adcx_reg adox_rm vmovq vcvtsi2sd vpinsrw movbe crc32 movdiri wruss; do
  a=$("$NM" "$art" | awk -v n="_$fn" '$3 == n { print $1 }')
  [ -n "$a" ] || fail "entry-gpr-reads: no symbol _$fn"
  a=$(printf '0x%x' "$((0x$a + 7))")
  awk -F '\t' -v a="$a" '$1 == "error" && $2 == "indirect-objc-entry" && $4 == a &&
    $5 == "objc entry point in r15 is read other than to call through it (a spill, a copy or an escape)"' "$T/out" |
    grep . >/dev/null || fail "entry-gpr-reads: _$fn is not refused at $a as a read of r15"
done
[ "$(grep -c '^error	indirect-objc-entry	' "$T/out")" = 9 ] || fail "entry-gpr-reads: $(grep -c '^error	indirect-objc-entry	' "$T/out") refusals, want one per twin"
# spec: src/objc/macho-reader.c write_rule -- adcx/adox write their reg operand (tests/objc/fixtures/adcx-clobber.S).
art="$T/adcx-clobber"
cc22 "$FX/adcx-clobber.S" -o "$art" -framework Foundation -lobjc
read_refs "$art"
measured 'adcx-clobber'
sel_in() { awk -F '\t' -v f="$1" '$2 == "dispatch-call" && $11 == f { print $13 }' "$T/out"; }
case $(sel_in _plain) in selref:*) ;; *) fail "adcx-clobber: _plain's selector is '$(sel_in _plain)', want a selref" ;; esac
case $(sel_in _adcx) in selref:*|'') fail "adcx-clobber: _adcx's selector is '$(sel_in _adcx)', want it unknown after adcx wrote rsi" ;; esac
# spec: src/objc/x86.c objc_x86_gpr_reads -- mulx reads rdx and its r/m operand, no other register (tests/objc/fixtures/entry-mulx.S).
art="$T/entry-mulx"
cc22 "$FX/entry-mulx.S" -o "$art" -lobjc
read_refs "$art"
refused 'entry-mulx' indirect-objc-entry
for fn in mulx_rm:r15 mulx_pp66:r15 mulx_rdx:rdx; do
  a=$("$NM" "$art" | awk -v n="_${fn%:*}" '$3 == n { print $1 }')
  [ -n "$a" ] || fail "entry-mulx: no symbol _${fn%:*}"
  a=$(printf '0x%x' "$((0x$a + 7))")
  awk -F '\t' -v a="$a" -v r="${fn#*:}" '$1 == "error" && $2 == "indirect-objc-entry" && $4 == a &&
    $5 == "objc entry point in " r " is read other than to call through it (a spill, a copy or an escape)"' "$T/out" |
    grep . >/dev/null || fail "entry-mulx: _${fn%:*} is not refused at $a as a read of ${fn#*:}"
done
[ "$(grep -c '^error	indirect-objc-entry	' "$T/out")" = 3 ] || fail "entry-mulx: $(grep -c '^error	indirect-objc-entry	' "$T/out") refusals, want 3 (_mulx_other reads neither)"
# spec: src/objc/macho-reader.c entry_escapes -- an entry point left in rax or rdx at a method's return stays refused; the
#       detail names a register the method's own type encoding returns nothing in (tests/objc/fixtures/return-register.S).
art="$T/return-register"
fxcc "$FX/return-register.S" -o "$art" -framework Foundation -lobjc
read_refs "$art"; refused 'return register' indirect-objc-entry
for want in 'tick: rax is returned: the method'"'"'s type encoding returns nothing in rax' \
            'rank rdx is returned: the method'"'"'s type encoding returns nothing in rdx' 'thing rax is returned'; do
  fn=${want%% *}; rest=${want#* }; reg=${rest%% *}; how=${rest#* }
  a=$(site "-[ReturnProbe $fn]" retq) || fail "return register: no ret in -[ReturnProbe $fn]"
  awk -F '\t' -v a="$a" -v d="objc entry point in $reg $how" '$1 == "error" && $4 == a && $5 == d' "$T/out" | grep . >/dev/null ||
    fail "return register: -[ReturnProbe $fn] is not refused at $a as '$how'"
done
passed_at _send_bits '*%rbx' 'a declaration of zzTakeBits: takes argument registers this reader does not count'
[ "$(grep -c '^error	' "$T/out")" = 4 ] || fail "return register: $(grep -c '^error	' "$T/out") errors, want 4"
# spec: src/objc/macho-reader.c "Argument registers" -- a catalogued name bound to a non-system library or by flat
#       lookup may be another function: all six count (tests/objc/fixtures/entry-elsewhere.S).
mkdir -p "$T/elsewhere"
cc22 -Wno-incompatible-library-redeclaration -dynamiclib "$FX/entry-elsewhere-lib.c" -install_name @rpath/libelsewhere.dylib \
  -o "$T/elsewhere/libelsewhere.dylib"
art="$T/elsewhere/entry-elsewhere"
cc22 "$FX/entry-elsewhere.S" -o "$art" -L"$T/elsewhere" -lelsewhere -Wl,-rpath,@loader_path -Wl,-U,_NSBeep -framework Foundation -lobjc
# platform: modern Xcode has no dyldinfo; drydock-macho-rewrite imports (its man page: one TSV row per bind, columns
#       arch ordinal kind install_name symbol weak stream) reads the binds on 10.9 and macOS 26 alike.
: "${DRYDOCK_MACHO_REWRITE:?names the built drydock-macho-rewrite (CTest sets it)}"
"$DRYDOCK_MACHO_REWRITE" imports "$art" | awk -F '\t' '$5 == "_write" && $4 == "@rpath/libelsewhere.dylib" { w = 1 }
  $5 == "_NSBeep" && $2 == "flat" { b = 1 } END { exit !(w && b) }' ||
  fail 'entry-elsewhere: write is not bound to libelsewhere, or NSBeep not by flat lookup'
read_refs "$art"
refused 'entry-elsewhere' indirect-objc-entry
passed_at _write_elsewhere _write
passed_at _beep_flat _NSBeep
# spec: src/objc/reference.c objc_rely_selector_gprs -- a shipped image's declaration, read after the code, that raises
#       respondsToSelector:'s bound past rcx makes entry-copy.S's `_responds` send cannot-measure at that send.
cc22 -dynamiclib "$FX/entry-copy-shipped.m" -o "$T/entry-copy-shipped.dylib" -lobjc
art="$T/entry-copy"
read_refs "$art" --shipped "$T/entry-copy-shipped.dylib"
refused 'entry-copy, shipped declaration' indirect-objc-entry
rs=$(site _responds '*%rbx')
awk -F '\t' -v a="$rs" '$1 == "error" && $2 == "indirect-objc-entry" && $4 == a &&
  $5 == "objc entry point in rcx is passed as an argument: a declaration of respondsToSelector: read after this send takes more argument registers"' "$T/out" |
  grep . >/dev/null || fail "entry-copy, shipped declaration: no reliance error at _responds $rs"
[ "$(grep -c '^error	' "$T/out")" = 1 ] || fail "entry-copy, shipped declaration: $(grep -c '^error	' "$T/out") errors, want 1"
art="$T/entry-escape-c"
cc22 -Os "$FX/entry-escape.m" -o "$art" -framework Foundation
read_refs "$art"
refused 'entry-escape.m' indirect-objc-entry
passed_at _sort_with_entry _qsort

# spec: src/objc/macho-reader.c header -- An inline jump table in __text that no data-in-code entry marks (Apple clang 6
#       -O0: tests/objc/fixtures/jump-table-entry.S) is data, and each case starts from the state at its jmp: an entry
#       point held in a register or spilled across the switch is followed into every case. A table its bound does not
#       match is not taken apart: its cases stay reached only indirectly, cannot-measure.
for n in 0 1; do
  fxcc -DFORM="$n" "$FX/jump-table-entry.S" -o "$T/table$n" -lobjc
  read_artifact "$T/table$n"
  measured "jump table form $n"
  [ "$(count dispatch-call)" = 4 ] || fail "jump table form $n: $(count dispatch-call) sends, want 4"
  [ "$(sends_of selref:hash | wc -l | tr -d ' ')" = 2 ] || fail "jump table form $n: the cases' sends are missing"
  grep '^limit	undecoded-bytes	0$' "$T/out" >/dev/null || fail "jump table form $n: the table was decoded as code"
done
fxcc -DFORM=2 "$FX/jump-table-entry.S" -o "$T/table2" -lobjc
read_artifact "$T/table2"; refused 'jump table form 2' indirect-objc-entry
# spec: src/objc/macho-reader.c jt_settle, flow_build -- a table entered past its bound is not followed, but its jmp
#       still reaches each of its entries: one also reached by a direct branch starts from the state at the jmp too,
#       so the entry point held there is followed into it (FORM 3; FORM 5 enters by a loop). An unfollowed indirect jump carries an entry
#       point its own block loads to the blocks reached only indirectly (FORM 4).
for n in 3 5; do
  fxcc -DFORM=$n "$FX/jump-table-entry.S" -o "$T/table$n" -lobjc
  read_artifact "$T/table$n"; refused "jump table form $n" indirect-objc-entry
  c0=$("$OTOOL" -tV "$T/table$n" | awk '$2 == "callq" && $3 == "*%r12" { n++; if (n == 2) { print $1; exit } }' | sed 's/^0*/0x/')
  grep "^error	indirect-objc-entry	x86_64	$c0	objc entry point in r12 is called through where another path left a different value\$" "$T/out" >/dev/null ||
    fail "jump table form $n: the direct-and-table case's call at $c0 is not refused"
  DRYDOCK_OBJC_JUMP_TABLES=1 "$DRYDOCK_OBJC_READER_DRIVER" --artifact "$T/table$n" 2>&1 >/dev/null |
    awk -F '\t' '$1 == "drydock-objc-jump-table" && $7 == "data"' | grep . >/dev/null || fail "jump table form $n: the table entered past its bound is followed"
done
fxcc -DFORM=4 "$FX/jump-table-entry.S" -o "$T/table4" -lobjc
read_artifact "$T/table4"; refused 'jump table form 4' indirect-objc-entry
[ "$(grep -c '^error	indirect-objc-entry	' "$T/out")" = 3 ] || fail "jump table form 4: the three cases are not refused"

# spec: src/objc/macho-reader.c header -- -O3 puts instructions between a table's bound check and its lea (SSE
#       arithmetic: tests/objc/fixtures/jt-sse.m from the pinned clang22, jt-reject-clobber.S from upstream iTerm2
#       3.0.15): the table is still taken apart when each of them writes no flags and neither reads nor writes a
#       register the bound, load and dispatch use, and the index is the compared register or a mov's copy of it.
#       An instruction that writes the index otherwise (cvttsd2si, or a mov from another register), or a sub on the
#       index itself (it then holds the difference), is not such a table: cannot-measure.
# platform: -no_data_in_code_info -- iTerm2 3.0.15 ships an empty LC_DATA_IN_CODE; clang22's linker would mark the table.
jt=$T/jt-sse
cc22 -O3 "$FX/jt-sse.m" -o "$jt" -framework Foundation -Wl,-no_data_in_code_info
pv='+[Probe preview:kind:a:b:]'
"$OTOOL" -tV "$jt" | awk -v f="$pv:" '$0 == f { on = 1; next } on && !/\t/ { exit }
  on && $2 == "ja" { ja = 1; next } ja && $2 == "leaq" { exit !div } ja && $2 ~ /^div/ { div = 1 }
  END { if (!ja) exit 1 }' || fail "jt_sse: clang22 -O3 no longer puts SSE between the bound and the lea in $pv"
read_artifact "$jt"
measured jt_sse
grep '^limit	undecoded-bytes	0$' "$T/out" >/dev/null || fail "jt_sse: the table was decoded as code"
for sel in objectForKey: description count allKeys allValues; do send "$pv" argument:- "selref:$sel"; done
[ "$(awk -F '\t' -v f="$pv" '$2 == "dispatch-call" && $11 == f && $12 ~ /^argument:/' "$T/out" | wc -l | tr -d ' ')" = 6 ] ||
  fail "jt_sse: the cases do not all start from the state at the jmp"
for c in 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18; do
  cc22 -DCLOBBER=$c "$FX/jt-reject-clobber.S" -o "$T/jt-clobber$c" -framework Foundation -lobjc -Wl,-no_data_in_code_info
done
read_artifact "$T/jt-clobber0"
measured 'jt_reject_clobber control'
[ "$(count dispatch-call)" = 4 ] || fail "jt_reject_clobber control: $(count dispatch-call) sends, want 4"
[ "$(sends_of selref:hash | wc -l | tr -d ' ')" = 2 ] || fail "jt_reject_clobber control: the cases' sends are missing"
grep '^limit	undecoded-bytes	0$' "$T/out" >/dev/null || fail "jt_reject_clobber control: the table was decoded as code"
read_artifact "$T/jt-clobber1"; refused jt_reject_clobber indirect-objc-entry
read_artifact "$T/jt-clobber2"; refused 'jt_reject_clobber by a move' indirect-objc-entry
read_artifact "$T/jt-clobber3"; refused 'jt_reject_clobber, a sub on the index' indirect-objc-entry
read_artifact "$T/jt-clobber4"
measured 'jt_reject_clobber, a sub after the copy'
[ "$(count dispatch-call)" = 4 ] || fail "jt_reject_clobber, a sub after the copy: $(count dispatch-call) sends, want 4"
# spec: src/objc/macho-reader.c jump_table_at -- the table's base may be copied after its lea and the load and add
#       made through the copy (iTerm2 3.0.15's _CoreSearch), and a move of an immediate into a register the table
#       does not use may stand between the ja and the lea (its -[PseudoTerminal canonicalizeWindowFrame]). A copy
#       written again before the load, an immediate written into the index, or a load into the base's own register
#       (the add then doubles the entry), is not such a table: cannot-measure.
for c in 5 7 14 18; do
  read_artifact "$T/jt-clobber$c"
  measured "jt_reject_clobber form $c"
  [ "$(count dispatch-call)" = 4 ] || fail "jt_reject_clobber form $c: $(count dispatch-call) sends, want 4"
  grep '^limit	undecoded-bytes	0$' "$T/out" >/dev/null || fail "jt_reject_clobber form $c: the table was decoded as code"
done
read_artifact "$T/jt-clobber6"; refused 'jt_reject_clobber, the base copy written again' indirect-objc-entry
read_artifact "$T/jt-clobber8"; refused 'jt_reject_clobber, an immediate into the index' indirect-objc-entry
read_artifact "$T/jt-clobber9"; refused 'jt_reject_clobber, the load into the base itself' indirect-objc-entry
# spec: src/objc/macho-reader.c byte_regs -- without REX, byte registers 4..7 are ah..bh: a write to ah writes the
#       index eax. A 32-bit copy of the table's address is not the address.
"$OTOOL" -tV "$T/jt-clobber12" | grep -q 'movb	%bl, %ah' || fail 'jt_reject_clobber form 12: no movb %bl, %ah'
read_artifact "$T/jt-clobber11"; refused 'jt_reject_clobber, movb $1, %ah on the index' indirect-objc-entry
read_artifact "$T/jt-clobber12"; refused 'jt_reject_clobber, movb %bl, %ah on the index' indirect-objc-entry
read_artifact "$T/jt-clobber13"; refused 'jt_reject_clobber, a 32-bit copy of the base' indirect-objc-entry
# spec: src/objc/macho-reader.c jump_table_at -- Intel SDM vol. 1 3.4.1.1: a 32-bit write zeroes its register's
#       upper half, a 32-bit cmp compares the lower half only. The index is bound only as a whole: by a 64-bit cmp,
#       or a 32-bit one of a register a 32-bit write made last, or a 32-bit copy of the compared half; a 32-bit copy
#       the other way, or a 64-bit write before a 32-bit cmp, leaves the upper half unbound.
read_artifact "$T/jt-clobber15"; refused 'jt_reject_clobber, the index the source of a 32-bit copy' indirect-objc-entry
read_artifact "$T/jt-clobber16"; refused 'jt_reject_clobber, a 32-bit cmp after a 64-bit write' indirect-objc-entry
read_artifact "$T/jt-clobber17"; refused 'jt_reject_clobber, a 32-bit cmp of a 64-bit copy' indirect-objc-entry
# spec: src/objc/macho-reader.c entry_escapes -- a table whose lea is hoisted out of its loop (iTerm2 3.0.15's
#       -[iTermTipCardViewController performLayoutForWidth:dry:origin:]) is not taken apart: each case's call is
#       refused, and its detail names the indirect jump this reader does not follow.
read_artifact "$T/jt-clobber10"; refused 'jt_reject_clobber, the lea hoisted' indirect-objc-entry
[ "$(grep -c '^error	indirect-objc-entry	.*	objc entry point in r12 is called through where another path left a different value: in code reached only through an indirect jump this reader does not follow$' "$T/out")" = 3 ] ||
  fail 'jt_reject_clobber, the lea hoisted: the three cases are not refused by name'

# spec: src/objc/macho-reader.c header -- A selector reference spilled to a frame slot is followed to its reload
#       when the one store reaching every path is still there: the frame's escaped addresses are only an enumeration
#       state and buffer given to countByEnumeratingWithState:objects:count:, whose extents do not reach the slot
#       (Apple clang 21 -Os for-in loops: tests/objc/fixtures/spilled-selector.S). The slot's own address escaping,
#       a write that reaches it, another value on some path, any other escape of a frame address, or a stack write
#       through an rsp of unknown offset leaves the selector unknown -- in a provider body, cannot-measure.
unknown_sels() { awk -F '\t' '$2 == "dispatch-call" && $13 !~ /^selref:/' "$T/out" | wc -l | tr -d ' '; }
fxcc -DFORM=0 "$FX/spilled-selector.S" -o "$T/spill0" -framework Foundation -lobjc
read_artifact "$T/spill0"
measured 'spilled selectors'
[ "$(count dispatch-call)" = 30 ] || fail "spilled selectors: $(count dispatch-call) sends, want 30"
[ "$(unknown_sels)" = 0 ] || fail "spilled selectors: $(unknown_sels) sends without their selector"
for sel in isFileURL addObject: absoluteString descriptorWithDescriptorType:data: numberOfItems insertDescriptor:atIndex: \
           descriptorWithString: appleEventWithEventClass:eventID:targetDescriptor:returnID:transactionID: setParamDescriptor:forKeyword:; do
  [ -n "$(sends_of "selref:$sel" | awk -F '\t' '$11 == "_url_events"')" ] || fail "spilled selectors: no _url_events send of $sel"
done
for form in 1:2 2:1 3:1 4:5 5:5 6:0; do
  n=${form%%:*} want=${form#*:}
  fxcc -DFORM="$n" "$FX/spilled-selector.S" -o "$T/spill$n" -framework Foundation -lobjc
  read_artifact "$T/spill$n"
  measured "spilled selectors form $n"
  [ "$(unknown_sels)" = "$want" ] || fail "spilled selectors form $n: $(unknown_sels) sends without their selector, want $want"
done
# spec: src/objc/macho-reader.c header -- A conventional frame is one where rbp is written only by its prologue and
#       restore: a bit test (bt) writes no register and keeps it; bts/btr on rbp do not. Clang 21 -Os code for Recaulk's
#       note_recent_files (tests/objc/fixtures/recents-loop.S) opens with one and calls through registers.
unknown_in() { awk -F '\t' -v fn="$1" '$2 == "dispatch-call" && $11 == fn && $13 ~ /^unknown:/' "$T/out" | wc -l | tr -d ' '; }
for form in 0:0 1:2 2:2; do
  n=${form%%:*} want=${form#*:}
  fxcc -DFORM="$n" "$FX/recents-loop.S" -o "$T/recents$n" -framework Foundation -framework CoreServices -lobjc
  read_artifact "$T/recents$n"
  measured "recents loop form $n"
  [ "$(unknown_in _note_recent_files)" = "$want" ] || fail "recents loop form $n: $(unknown_in _note_recent_files) sends without their selector, want $want"
done
read_artifact "$T/recents0"
for sel in isFileURL addObject:; do
  [ -n "$(sends_of "selref:$sel" | awk -F '\t' '$11 == "_note_recent_files"')" ] || fail "recents loop: no send of $sel"
done
# spec: src/objc/macho-reader.c header -- After a frame address escapes to a callee outside the enumeration contract,
#       a spilled selector's slot that lies wholly below the lowest such address stays known: the callee is assumed never
#       to write below what it was given, as for every other slot. An address derived from an escaped one, or one that
#       escapes other than to a call, keeps no slot (Recaulk workspace.m:129: tests/objc/fixtures/escaped-frame-slot.S).
for form in 0:0 1:2 2:1 3:2 4:2; do
  n=${form%%:*} want=${form#*:}
  fxcc -DFORM="$n" "$FX/escaped-frame-slot.S" -o "$T/escaped$n" -framework Foundation -lobjc
  read_artifact "$T/escaped$n"
  measured "escaped frame slot form $n"
  [ "$(unknown_in _target_loop)" = "$want" ] || fail "escaped frame slot form $n: $(unknown_in _target_loop) sends without their selector, want $want"
done
read_artifact "$T/escaped0"
for sel in objectAtIndex: setAttributeDescriptor:forKeyword:; do
  [ -n "$(sends_of "selref:$sel" | awk -F '\t' '$11 == "_target_loop"')" ] || fail "escaped frame slot: no send of $sel"
done
read_artifact "$T/escaped2"
[ -n "$(sends_of "selref:setAttributeDescriptor:forKeyword:" | awk -F '\t' '$11 == "_target_loop"')" ] ||
  fail 'escaped frame slot form 2: the slot below the escaped address lost its selector'
# spec: src/objc/macho-reader.c "Merged calls" -- a call a compiler merged from the sends of several paths is read
#       once per incoming path, when its block is entered by direct edges only and every path names its selector and
#       its receiver: one dispatch row per path, with that path's operands and, in column 16, the address of the
#       predecessor's last instruction (tests/objc/fixtures/merged-send.S). A path whose selector the reader does
#       not model keeps the one row with the meet's operands, its selector unknown; a call measured once has "-" there.
at() { b=$("$NM" "$art" | awk -v f="$1" '$3 == f {print $1}'); printf '0x%x' $((0x$b + $2)); }   # at FUNCTION OFFSET
# spec: src/objc/macho-reader.c "Merged calls" -- rows_at ADDRESS: "receiver selector incoming" of each dispatch row at ADDRESS.
rows_at() { awk -F '\t' -v a="$1" '$2 == "dispatch-call" && $4 == a {print $12, $13, $16}' "$T/out"; }
# spec: src/objc/macho-reader.c "Merged calls" -- row_is ADDRESS N PATTERN...: exactly N rows at ADDRESS, and each PATTERN (a shell pattern) matches one of them.
row_is() {
  ra=$1 rn=$2; shift 2
  rows_at "$ra" >"$T/rows"
  [ "$(grep -c . "$T/rows")" = "$rn" ] || fail "$art: $(grep -c . "$T/rows") dispatch rows at $ra, want $rn: $(cat "$T/rows")"
  for pat in "$@"; do
    hit=0
    while IFS= read -r line; do case "$line" in $pat) hit=1 ;; esac; done <"$T/rows"
    [ "$hit" = 1 ] || fail "$art: no dispatch row at $ra like '$pat': $(cat "$T/rows")"
  done
}
for n in 0 1 2 3; do
  art="$T/merged$n"
  fxcc -DFORM="$n" "$FX/merged-send.S" -o "$art" -framework Foundation -lobjc
  read_artifact "$art"
  measured "merged send form $n"
  case $n in
    0) row_is "$(at _merged 0x2e)" 2 "classref:*:NSArray selref:*:array $(at _merged 0x1b)" \
                                     "classref:*:NSArray selref:*:arrayWithObject: $(at _merged 0x24)"
       row_is "$(at _merged 0x3e)" 1 "result:$(at _merged 0x2e):- selref:*:count -" ;;
    1) row_is "$(at _merged 0x2e)" 1 "classref:*:NSArray unknown:* -" ;;
    2) row_is "$(at _merged 0x2e)" 2 "classref:*:NSArray selref:*:array $(at _merged 0x1b)" \
                                     "classref:*:NSDictionary selref:*:dictionary $(at _merged 0x24)" ;;
    3) row_is "$(at _merged 0x41)" 2 "result:$(at _merged 0x1b):- selref:*:count $(at _merged 0x21)" \
                                     "result:$(at _merged 0x31):- selref:*:count $(at _merged 0x31)" ;;
  esac
done
# spec: x86.h objc_x86_rel_transfer -- every conditional transfer, loop/loope/loopne, jrcxz and xbegin's abort among them,
#       is an edge of the receiver dataflow (tests/objc/fixtures/branch-edges.S): the edge's receiver reaches the send as
#       its jne control's does. An abort leaves rax unknown; xend writes no register.
edge_rows() { awk -F '\t' '$2 == "dispatch-call" && $11 == "_edges" {print $12}' "$T/out" | sed 's/:0x[0-9a-f]*:/:/' | sort | tr '\n' ' '; }
for n in 0 1 2 3 4 5 6 7 8 9; do
  art="$T/edges$n"
  fxcc -DFORM="$n" "$FX/branch-edges.S" -o "$art" -framework AppKit -framework Foundation -lobjc
  read_artifact "$art"
  measured "branch edges form $n"
  case $n in 8) want='unknown:- ' ;; 9) want='classref:NSWindow ' ;; *) want='classref:NSString classref:NSWindow ' ;; esac
  [ "$(edge_rows)" = "$want" ] || fail "branch edges form $n: the send's receivers are '$(edge_rows)', want '$want'"
done
# spec: x86.h objc_x86_rel_transfer -- a transfer to an import stub is a call or tail call of that import whatever its
#       form: call, jmp, jcc (0F 8x, 7x), EB, loopne/loope/loop, jrcxz or xbegin (tests/objc/fixtures/stub-transfer.S).
#       A swizzle refuses, a send is read, a class_addMethod is a registration; and strict blocks the first two.
# put_bytes FILE OFFSET OCTAL...: write bytes in place.
put_bytes() { pf=$1 po=$2; shift 2; pb=; for o in "$@"; do pb="$pb\\$o"; done; printf "$pb" | dd of="$pf" bs=1 seek="$po" conv=notrunc 2>/dev/null; }
# xfer_patch FILE FORM: the jne rel32 at _site+0x11 rewritten as FORM (j8 eb loopne loope loop jrcxz xbegin), same target.
xfer_patch() {
  xa=$(printf '%x' $((0x$("$NM" "$1" | awk '$3 == "_site" { print $1 }') + 0x11)))
  sec=$("$OTOOL" -l "$1" | awk '$1 == "sectname" { sn = $2 } $1 == "addr" && sn == "__text" { print $2; exit }')
  off=$("$OTOOL" -l "$1" | awk '$1 == "sectname" { sn = $2 } $1 == "offset" && sn == "__text" { print $2; exit }')
  xo=$(( 0x$xa - sec + off ))
  d=$(od -A n -t d4 -j $((xo + 2)) -N 4 "$1" | tr -d ' ')
  r8=$(( d + 4 ))
  [ "$r8" -le 127 ] || fail "xfer_patch: the stub is $r8 bytes past a rel8 transfer"
  o8=$(printf '%03o' "$r8")
  case $2 in
    j8) put_bytes "$1" "$xo" 165 "$o8" 220 220 220 220 ;;
    eb) put_bytes "$1" "$xo" 353 "$o8" 220 220 220 220 ;;
    loopne) put_bytes "$1" "$xo" 340 "$o8" 220 220 220 220 ;;
    loope) put_bytes "$1" "$xo" 341 "$o8" 220 220 220 220 ;;
    loop) put_bytes "$1" "$xo" 342 "$o8" 220 220 220 220 ;;
    jrcxz) put_bytes "$1" "$xo" 343 "$o8" 220 220 220 220 ;;
    xbegin) put_bytes "$1" "$xo" 307 370 ;;
  esac
}
for tg in 1 2 3; do
  for form in call jmp j32 j8 eb loopne loope loop jrcxz xbegin; do
    mkdir -p "$T/xfer$tg-$form"; art="$T/xfer$tg-$form/site"
    case $form in call) xf=0 ;; jmp) xf=1 ;; *) xf=2 ;; esac
    fxcc -DTARGET=$tg -DXFER=$xf "$FX/stub-transfer.S" -o "$art" -framework AppKit -framework Foundation -lobjc
    case $form in call|jmp|j32) ;; *) xfer_patch "$art" "$form" ;; esac
    read_artifact "$art"
    case $tg in
      1) refused "stub transfer $form" runtime-method-swizzle
         grep '^error	runtime-method-swizzle	.*	_method_exchangeImplementations: ' "$T/out" >/dev/null ||
           fail "stub transfer $form: the swizzle is not named" ;;
      2) [ "$(awk -F '\t' '$2 == "dispatch-call" && $11 == "_site" { print $12 }' "$T/out" | sed 's/:0x[0-9a-f]*:/:/')" = classref:NSWindow ] ||
           fail "stub transfer $form: no send of +[NSWindow string] read: $(grep dispatch-call "$T/out")" ;;
      3) has method-registration 8=class_addMethod ;;
    esac
  done
done
for form in j32 j8 xbegin; do
  for tg in 1 2; do
    rep="$T/xfer$tg-$form.json"; rm -f "$rep"
    rc=0; "$DRYDOCK_OBJC" analyze --artifact "$T/xfer$tg-$form/site" --root "$T/xfer$tg-$form" --references "$REF" --report "$rep" --mode strict >"$T/strict.out" 2>&1 || rc=$?
    case $tg in 1) want=4 ;; 2) want=1 ;; esac
    [ "$rc" = "$want" ] || fail "stub transfer $form target $tg: strict exit $rc, want $want: $(head -2 "$T/strict.out")"
  done
done
# spec: src/objc/macho-reader.c tail_jump, call_arg_regs -- a conditional tail call is a tail call: an objc entry point
#       in an argument register there is passed as an argument, but not past the bound its send's selector gives
#       (tests/objc/fixtures/entry-tail.S).
for n in 0 1 2 3; do
  fxcc -DFORM="$n" "$FX/entry-tail.S" -o "$T/entry-tail$n" -framework AppKit -lobjc
  read_refs "$T/entry-tail$n"
  case $n in
    0|1) refused "entry tail form $n" indirect-objc-entry
         grep '^error	indirect-objc-entry	.*	objc entry point in rdi is passed as an argument$' "$T/out" >/dev/null ||
           fail "entry tail form $n: not refused as passed as an argument" ;;
    *) measured "entry tail form $n" ;;
  esac
done
# spec: src/objc/macho-reader.c transfer_values -- a conditional tail call's callee never returns here, so its fallthrough keeps
#       a frame slot an escaped frame address may reach; a call does not (tests/objc/fixtures/kill-tail.S).
for n in 0 1; do
  fxcc -DFORM="$n" "$FX/kill-tail.S" -o "$T/kill-tail$n" -framework Foundation -lobjc
  read_refs "$T/kill-tail$n"
  case $n in 0) want=selref:string ;; 1) want=unknown:- ;; esac
  got=$(awk -F '\t' '$2 == "dispatch-call" && $11 == "_kill_tail" { print $13 }' "$T/out" | sed 's/:0x[0-9a-f]*:/:/')
  [ "$got" = "$want" ] || fail "kill tail form $n: the send's selector reads '$got', want '$want'"
done
# fs_drop FILE SYMBOL: FILE's LC_FUNCTION_STARTS rewritten to end before SYMBOL's entry.
fs_drop() {
  fa=$(( 0x$("$NM" "$1" | awk -v s="$2" '$3 == s { print $1 }') ))
  fo=$("$OTOOL" -l "$1" | awk '$2 == "LC_FUNCTION_STARTS" { f = 1 } f && $1 == "dataoff" { print $2; exit }')
  fn=$("$OTOOL" -l "$1" | awk '$2 == "LC_FUNCTION_STARTS" { f = 1 } f && $1 == "datasize" { print $2; exit }')
  fp=$(od -A n -t u1 -v -j "$fo" -N "$fn" "$1" | awk -v fa="$fa" '
    BEGIN { a = 4294967296; v = 0; m = 1; s = 1 }
    { for (i = 1; i <= NF; i++) { if (s) { p = n; s = 0 } n++; v += ($i % 128) * m; m *= 128
        if ($i < 128) { if (!v) exit; a += v; if (a == fa) { print p; exit } v = 0; m = 1; s = 1 } } }')
  [ -n "$fp" ] || fail "fs_drop: $2 has no entry in $1's LC_FUNCTION_STARTS"
  put_bytes "$1" $((fo + fp)) 000
}
# spec: src/objc/macho-reader.c scan_function -- a jcc to a target known by symbol or --bridge-root is checked as a jmp to it
#       is, though no function start separates the two: the binary has no LC_FUNCTION_STARTS, or its starts omit the target
#       (tests/objc/fixtures/text-target.S).
for t in 0 1 2; do
  case $t in
    0) sym=__RNvMNtNtCs2WYrep5oUp8_5objc215___macro_helpers5cacheNtB2_9CachedSel5fetch ;;
    1) sym=__RNvMs2_NtCs2ucXwfqiSr7_5objc27runtimeNtB5_3Sel18register_unchecked ;;
    2) sym=_fixture_bridge ;;
  esac
  for x in 0 1; do
    fxcc -DTGT="$t" -DXFER="$x" "$FX/text-target.S" -o "$T/text-nofs$t$x" -Wl,-no_function_starts
    fxcc -DTGT="$t" -DXFER="$x" "$FX/text-target.S" -o "$T/text-drop$t$x"
    "$OTOOL" -l "$T/text-nofs$t$x" | grep LC_FUNCTION_STARTS >/dev/null && fail "text target $t$x: -no_function_starts kept LC_FUNCTION_STARTS"
    fs_drop "$T/text-drop$t$x" "$sym"
    for v in nofs drop; do
      art="$T/text-$v$t$x"
      case $t in
        2) rc=0; "$DRYDOCK_OBJC_READER_DRIVER" --artifact "$art" --bridge-root "$(at _fixture_bridge 0)" >"$T/out" 2>"$T/err" || rc=$?
           measured "text target $v$t$x"
           [ "$(count bridge-call)" = 1 ] || fail "text target $v$t$x: $(count bridge-call) bridge-call rows, want 1" ;;
        *) read_artifact "$art"
           case $t in 0) refused "text target $v$t$x" unrecognized-fetch-site ;; 1) refused "text target $v$t$x" computed-selector-producer ;; esac ;;
      esac
    done
  done
done
# spec: src/objc/macho-reader.c entry_escapes -- at a merged send whose meet has no selector, the entry point's registers are
#       weighed per incoming path against that path's own bound (tests/objc/fixtures/merged-send-arg.S, upstream iTerm2
#       3.0.15's -[iTermEditKeyActionWindowController ok:]): a copy in rdx where every path's selector takes no parameter
#       is measured; a path whose selector takes rdx, or whose selector the reader does not know, is cannot-measure.
for n in 0 1 2; do
  art="$T/merged-arg$n"
  fxcc -DFORM="$n" "$FX/merged-send-arg.S" -o "$art" -framework Foundation -lobjc
done
art="$T/merged-arg0"; read_refs "$art"; measured 'merged send, an entry point copy in rdx'
[ "$(count dispatch-call)" = 2 ] || fail "merged send, an entry point copy in rdx: $(count dispatch-call) sends, want 2"
call=$(at _merged_arg 0x2e)
for n in 1 2; do
  art="$T/merged-arg$n"; read_refs "$art"; refused "merged send form $n, an entry point copy in rdx" indirect-objc-entry
  case $n in 1) want='objc entry point in rdx is passed as an argument' ;;
             2) want="objc entry point in rdx is passed as an argument: this send's selector is not known on every path" ;; esac
  awk -F '\t' -v a="$call" -v w="$want" '$1 == "error" && $4 == a && $5 == w' "$T/out" | grep . >/dev/null ||
    fail "merged send form $n, an entry point copy in rdx: not refused at $call as '$want'"
done
# spec: tests/objc/fixtures/open-urls-merge.S header -- open_urls_with_ops: the spilled selectors of lines 88, 63 and 65 are
#       followed; line 97's merged send is two, +[NSMutableDictionary dictionary] from +0x76e and -autorelease of the
#       mutableCopy result from +0x333; line 125's reload past escapes to callees, of frame addresses all above its slot, is
#       setAttributeDescriptor:forKeyword:, and no send is unknown but the merged one's own.
art="$T/openmerge"
fxcc "$FX/open-urls-merge.S" -o "$art" -framework AppKit -framework Foundation -lobjc
read_artifact "$art"
measured 'open_urls_with_ops'
for o in 0x254:isFileURL 0x566:raise:format: 0x6c6:raise:format:; do
  row_is "$(at _open_urls_with_ops "${o%%:*}")" 1 "* selref:*:${o#*:} -"
done
row_is "$(at _open_urls_with_ops 0x778)" 2 \
  "classref:*:NSMutableDictionary selref:*:dictionary $(at _open_urls_with_ops 0x76e)" \
  "result:$(at _open_urls_with_ops 0x323):- selref:*:autorelease $(at _open_urls_with_ops 0x333)"
row_is "$(at _open_urls_with_ops 0xa36)" 1 "* selref:*:setAttributeDescriptor:forKeyword: -"
[ "$(unknown_in _open_urls_with_ops)" = 0 ] || fail "open_urls_with_ops: $(unknown_in _open_urls_with_ops) sends without their selector, want 0"

# spec: src/objc/report.h OBJC_EV_BRIDGE_CALL -- reader: calls to a bridge root. tests/objc/fixtures/table-consumer.m -DBRIDGE
#       calls bridge-provider.m's FixtureBridge four times: two objc_getClass literals (one a tail jump), two +class results.
art="$T/bridge"
fxcc -Os -fobjc-arc -c "$FX/bridge-provider.m" -o "$T/bridge-provider.o"
fxcc -DBRIDGE "$FX/table-consumer.m" "$T/bridge-provider.o" -o "$art" -framework AppKit -framework Foundation -lobjc
root=$(at _FixtureBridge 0)
read_artifact "$art"
measured 'bridge: no root named'
[ "$(count bridge-call)" = 0 ] || fail "bridge: $(count bridge-call) bridge-call rows with no --bridge-root, want 0"
rc=0; "$DRYDOCK_OBJC_READER_DRIVER" --artifact "$art" --bridge-root "$root" >"$T/out" 2>"$T/err" || rc=$?
measured 'bridge: root named'
jumps=0
for site in $(awk -F '\t' '$2 == "bridge-call" { print $4 }' "$T/out"); do
  "$OTOOL" -arch x86_64 -tv "$art" | awk -v a="$(printf '%016x' "$site")" '$1 == a && $2 == "jmp"' | grep . >/dev/null && jumps=$((jumps + 1))
done
[ "$jumps" = 1 ] || fail "bridge: $jumps bridge-call rows at a jmp, want the one tail call"
bridged=$(awk -F '\t' '$2 == "bridge-call" { split($12, r, ":"); print r[1] ":" r[3] }' "$T/out" | sort | tr '\n' ' ')
[ "$bridged" = 'class-literal:FixtureBridgedCell class-literal:FixtureBridgedView result:- result:- ' ] ||
  fail "bridge: the bridge-call receivers are '$bridged'"
awk -F '\t' -v r="$root" '$2 == "bridge-call" && $5 != r' "$T/out" | grep . >/dev/null && fail 'bridge: a bridge-call not to the root'

# spec: src/objc/macho-reader.c header -- The real defective artifact, when the caller supplies it (never fetched, modified or run).
if [ -n "${MAVERGREEN_OBJC_CODEX_ARTIFACT:-}" ]; then
  sum=$(shasum -a 256 "$MAVERGREEN_OBJC_CODEX_ARTIFACT" | cut -d' ' -f1)
  [ "$sum" = 1d056b0d4ada3d74b4c0f4c5450bc06856bfdbc504320fa430a4249f640f6c40 ] || fail "unexpected Codex artifact $sum"
  read_artifact "$MAVERGREEN_OBJC_CODEX_ARTIFACT"
  measured codex-0.165.0
  [ "$(count sel-cache)" = 47 ] && [ "$(count class-cache)" = 11 ] || fail 'Codex cache statics miscounted'
  awk -F '\t' '($2 == "sel-cache" && $8 == "-") || ($2 == "class-cache" && $9 == "-")' "$T/out" | grep . >/dev/null &&
    fail 'a Codex cache without its name'
  has sel-cache 7="$OPEN"
  has sel-register 7=isVoiceOverEnabled 8=NSSelectorFromString
  has sel-register 7=accessibilityDisplayShouldReduceMotion 8=NSSelectorFromString
  # spec: src/objc/macho-reader.c header -- Task 1 Step 3 inventory: every send's selector from a named cache; receivers by measured form.
  [ "$(count sel-register)" = 4 ] && [ "$(count class-lookup)" = 2 ] && [ "$(count cache-fetch)" = 106 ] &&
    [ "$(count cache-use)" = 124 ] || fail 'Codex producer inventory changed'
  forms=$(awk -F '\t' '$2 == "dispatch-call" { split($12, r, ":"); split($13, s, ":"); print $9, r[1], s[1] }' "$T/out" | sort | uniq -c |
          awk '{ printf "%s %s %s %s;", $2, $3, $4, $1 }')
  [ "$forms" = 'objc_alloc class-cache none 6;objc_msgSend argument sel-cache 8;objc_msgSend class-cache sel-cache 13;objc_msgSend class-literal sel-cache 2;objc_msgSend result sel-cache 27;objc_msgSend unknown sel-cache 31;' ] ||
    fail "Codex dispatch operand forms changed: $forms"
  awk -F '\t' '$2 == "dispatch-call" && $13 ~ /^sel-cache:/ && $13 ~ /:-$/' "$T/out" | grep . >/dev/null && fail 'a Codex send with an unnamed selector cache'
  fed=$(awk -F '\t' '$2 == "dispatch-call" && $9 == "objc_msgSend" { split($13, s, ":"); print s[2] }' "$T/out" | sort -u | wc -l | tr -d ' ')
  [ "$fed" = 46 ] || fail "$fed selector caches feed sends, want 46 of 47"
  [ -z "$(sends_of sel-cache:init)" ] && [ "$(sends_of sel-cache:new | wc -l | tr -d ' ')" = 1 ] || fail 'Codex init/new sends changed'
  send __RNvNtNtCs2ucXwfqiSr7_5objc215___macro_helpers10null_error17create_null_error class-literal:NSString sel-cache:stringWithUTF8String:
  send __RNvNtNtCs2ucXwfqiSr7_5objc215___macro_helpers10null_error17create_null_error class-literal:NSError sel-cache:errorWithDomain:code:userInfo: result:-
  [ "$(sends_of sel-cache:respondsToSelector: | awk -F '\t' '{ print $14 }' | sed 's/:0x[0-9a-f]*:/:/' | sort | tr '\n' ' ')" = \
    'sel-nsstring:accessibilityDisplayShouldReduceMotion sel-nsstring:isVoiceOverEnabled ' ] || fail 'guard queries are not the respondsToSelector: arguments'
  echo "objc-reader: real Codex 0.165.0 artifact read ($(count cache-fetch) fetch sites, $(count cache-use) cache uses, $(count dispatch-call) dispatch calls)"
fi
# spec: src/objc/report.h objc_image_rebased -- a pointer dyld rebases is covered, a word in the same section is not.
fxcc "$FX/rebased.c" -o "$T/rebased"
slot() { "$NM" -arch x86_64 "$T/rebased" | awk -v n="_$1" '$3 == n { print $1 }'; }
rebased() { "$DRYDOCK_OBJC_READER_DRIVER" --rebased "$T/rebased" "$1"; }
[ "$(rebased "$(slot rebased_ptr)")" = 1 ] || fail 'a rebased pointer in __DATA,__const is not reported rebased'
[ "$(rebased "$(slot unrebased_word)")" = 0 ] || fail 'an unrebased word in __DATA,__const is reported rebased'
[ "$(rebased 0)" = 0 ] || fail 'an address outside every segment is reported rebased'
# spec: src/objc/report.h objc_image_function -- ascending, no address twice.
"$DRYDOCK_OBJC_READER_DRIVER" --functions "$T/rebased" >"$T/fns"
[ "$(wc -l <"$T/fns")" -gt 0 ] || fail 'no function starts read from the fixture'
awk 'NR > 1 && $1 <= prev { bad = 1 } { prev = $1 } END { exit bad }' "$T/fns" || fail 'function starts are not strictly ascending'
# spec: src/objc/report.h objc_image_rebased -- only a rebase that slides all 8 bytes counts: the same slot rebased as a
#       32-bit TEXT_ABSOLUTE32 (the stream's SET_TYPE_IMM byte 0x11 -> 0x12, hand-patched) is not a pointer.
cp "$T/rebased" "$T/rebased32"
roff=$("$OTOOL" -arch x86_64 -l "$T/rebased32" | awk '$1 == "rebase_off" { print $2; exit }')
[ "$(od -An -tx1 -j "$roff" -N1 "$T/rebased32" | tr -d ' ')" = 11 ] || fail 'the rebase stream does not start with SET_TYPE_IMM(POINTER)'
printf '\022' | dd of="$T/rebased32" bs=1 seek="$roff" conv=notrunc 2>/dev/null
[ "$("$DRYDOCK_OBJC_READER_DRIVER" --rebased "$T/rebased32" "$(slot rebased_ptr)")" = 0 ] || fail 'a 32-bit absolute rebase is reported as a rebased pointer'
# spec: src/objc/macho-reader.c load_tables -- two caches at one address are cache-alias, naming the later symbol in strcmp
#       order whatever order the host's qsort leaves ties in (tests/objc/fixtures/cache-alias.S).
fxcc "$FX/cache-alias.S" -o "$T/cache-alias"
read_artifact "$T/cache-alias"; refused 'aliased caches' cache-alias
grep '^error	cache-alias	.*	__RNvNvNtNtNtCs2WYrep5oUp8_5objc27runtime8nsobject16NSObjectProtocol7isEqual10CACHED_SEL$' "$T/out" >/dev/null ||
  fail 'aliased caches: the detail is not the later symbol in strcmp order'
# spec: src/objc/report.h objc_image_bound_lib_at -- a slot bound to a dylib's weak definition has a bind and a weak bind
#       (no ordinal, so "(this image)"); the bind's library is the answer on every host, and a weak-bind-only slot keeps its own.
fxcc -dynamiclib "$FX/weak-bind-lib.c" -o "$T/libweakdef.dylib" -install_name @rpath/libweakdef.dylib
fxcc "$FX/weak-bind.c" -o "$T/weak-bind" -L"$T" -lweakdef
wslot() { "$NM" -arch x86_64 "$T/weak-bind" | awk -v n="_$1" '$3 == n { print $1 }'; }
lib=$("$DRYDOCK_OBJC_READER_DRIVER" --bound-lib "$T/weak-bind" "$(wslot lib_slot)")
[ "$lib" = @rpath/libweakdef.dylib ] || fail "a slot with a bind and a weak bind is bound to $lib, not its bind's library"
lib=$("$DRYDOCK_OBJC_READER_DRIVER" --bound-lib "$T/weak-bind" "$(wslot own_slot)")
[ "$lib" = '(this image)' ] || fail "a slot only the weak-bind stream binds is bound to $lib, not (this image)"
echo 'objc-reader: conventional, objc2, plain, fat and cannot-measure fixtures pass'
passed=1
echo 'PASS: objc-reader-test.sh'
