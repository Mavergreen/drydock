#!/bin/sh
# platform: host-agnostic
set -eu

GATE="${DRYDOCK_LEXBOR_GATE:-}"
[ -n "$GATE" ] && [ -x "$GATE" ] || { echo "DRYDOCK_LEXBOR_GATE must point to drydock-lexbor-gate" >&2; exit 2; }

D="$(mktemp -d "${TMPDIR:-/tmp}/drydock-lexbor-test.XXXXXX")"
trap 'rm -rf "${D:?}"' EXIT INT TERM

fail() { echo "FAIL: $*" >&2; exit 1; }

run_expect() {
  name="$1"
  want_rc="$2"
  shift 2
  out="$D/$name.json"
  rc=0
  "$GATE" "$D/$name.html" >"$out" || rc=$?
  [ "$rc" -eq "$want_rc" ] || fail "$name: rc=$rc want=$want_rc out=$(cat "$out")"
  for needle in "$@"; do
    grep -Fq -- "$needle" "$out" || fail "$name: missing '$needle' in $(cat "$out")"
  done
}

# 1. Clean external script with exact UTF-8 byte offsets and coverage:false
printf '<!doctype html><meta charset="utf-8"><script src="helper.js"></script>\n' >"$D/clean.html"
run_expect clean 0 \
  '"status":"incomplete","coverage":false' \
  '"prescan":"utf-8","prescan_valid_utf8":1' \
  '"raw_value":"helper.js"' \
  '"charset_safe":1' \
  '"meta_charset_count":1' \
  '"ok":1'

# 2. Entity-encoded src stays raw (downstream page.c refuses '&')
printf '<!doctype html><script src="a&#46;js"></script>' >"$D/entity.html"
run_expect entity 0 \
  '"coverage":false' \
  '"raw_value":"a&#46;js"'

# 3. Multibyte UTF-8 inline span
printf '<!-- \303\251\303\251 --><script>let a = 1;</script>' >"$D/utf8.html"
run_expect utf8 0 \
  '"kind":"inline"' \
  '"body_start":21,"body_end":31'

# 3b. Inline script with attributes reports exact body span (not attribute text)
printf '<script type="module">let a = 1;</script>' >"$D/inline_attr.html"
run_expect inline_attr 0 \
  '"kind":"inline","script_type":"module","tag_start":0,"body_start":22,"body_end":32'

# 3c. Empty inline script with attributes reports zero-length body
printf '<script type="module"></script>' >"$D/inline_empty.html"
run_expect inline_empty 0 \
  '"kind":"inline","script_type":"module","tag_start":0,"body_start":22,"body_end":22'

# 3d. script_type classification (classic, module, MIME, empty, bool, dup/entity/unknown)
printf '<script src="a.js"></script>' >"$D/st_none.html"
run_expect st_none 0 '"script_type":"classic"'
printf '<script type="" src="a.js"></script>' >"$D/st_empty.html"
run_expect st_empty 0 '"script_type":"classic"'
printf '<script type src="a.js"></script>' >"$D/st_bool.html"
run_expect st_bool 0 '"script_type":"classic"'
printf '<script type=" TEXT/JavaScript " src="a.js"></script>' >"$D/st_mime.html"
run_expect st_mime 0 '"script_type":"classic"'
printf '<script type=" Module " src="a.js"></script>' >"$D/st_mod.html"
run_expect st_mod 0 '"script_type":"module"'
printf '<script type="module" type="text/javascript" src="a.js"></script>' >"$D/st_dup.html"
run_expect st_dup 0 '"script_type":"unknown"'
printf '<script type="&#x6d;odule" src="a.js"></script>' >"$D/st_ent.html"
run_expect st_ent 0 '"script_type":"unknown"'
printf '<script type="text/javascript;charset=utf-8" src="a.js"></script>' >"$D/st_param.html"
run_expect st_param 0 '"script_type":"unknown"'
printf '<script type="importmap">{}</script>' >"$D/st_imap.html"
run_expect st_imap 0 '"script_type":"unknown"'
printf '<script type="application/json">{}</script>' >"$D/st_json.html"
run_expect st_json 0 '"script_type":"unknown"'
printf '<script type="   " src="a.js"></script>' >"$D/st_ws.html"
run_expect st_ws 0 '"script_type":"unknown"'
printf '<script type=>x()</script>' >"$D/st_eq.html"
run_expect st_eq 0 '"kind":"inline","script_type":"classic"'
printf '<script src="a.js" type="module"></script>' >"$D/st_src_first.html"
run_expect st_src_first 0 '"script_type":"module","tag_start":0'
printf '<script>x()</script type="module">' >"$D/st_close_attr.html"
run_expect st_close_attr 0 '"kind":"inline","script_type":"classic"' '"malformed_script_end":1'
printf '<script type="module">1</script><script>2</script>' >"$D/st_reset.html"
run_expect st_reset 0 '"script_type":"module"' '"script_type":"classic"'
printf '<script type="module" src="a.js" src="b.js"></script>' >"$D/st_dupsrc_mod.html"
run_expect st_dupsrc_mod 0 '"script_type":"module"' '"duplicate_src":1'

# 4. Duplicate src attribute retained (keep_duplicate_set)
printf '<!doctype html><script src="a.js" src="b.js"></script>' >"$D/dup.html"
run_expect dup 0 \
  '"duplicate_src":1' \
  '"raw_value":"a.js"'

# 5. Foreign content (<svg>/<math>)
printf '<!doctype html><svg><script href="s.js"/></svg>' >"$D/svg.html"
run_expect svg 0 \
  '"foreign_content":1' \
  '"unclosed_script":1'

# 6. meta http-equiv="content-type" + non-UTF-8 prescan
printf '<!doctype html><meta http-equiv="content-type" content="text/html; charset=iso-8859-1"><script src="a.js"></script>' >"$D/mct.html"
run_expect mct 0 \
  '"prescan":"iso-8859-1","prescan_valid_utf8":0' \
  '"charset_safe":0' \
  '"meta_content_type":1'

# 7. Duplicate meta charset (count=2) and single utf-16 alias both fail charset_safe
printf '<!doctype html><meta charset="utf-8"><meta charset="utf-16"><script src="a.js"></script>' >"$D/dupmeta.html"
run_expect dupmeta 0 \
  '"charset_safe":0,"meta_charset_count":2'
printf '<!doctype html><meta charset="utf-16"><script src="a.js"></script>' >"$D/single_utf16.html"
run_expect single_utf16 0 \
  '"prescan":"UTF-8","prescan_valid_utf8":1' \
  '"charset_safe":0,"meta_charset_count":1'

# 8. UTF-8 BOM stripped for tree builder (no-quirks) while bom:8 preserved
printf '\357\273\277<!doctype html><meta charset="iso-8859-1"><script src="a.js"></script>' >"$D/bom.html"
run_expect bom 0 \
  '"bom":8' \
  '"prescan_valid_utf8":0' \
  '"compat":"no-quirks"' \
  '"charset_safe":0'

# 9. Template / noscript / base / malformed end / unclosed flags
printf '<!doctype html><template><script src="t.js"></script></template>' >"$D/tmpl.html"
run_expect tmpl 0 '"template":1' '"scripts":0'
printf '<!doctype html><noscript><script src="n.js"></script></noscript>' >"$D/ns.html"
run_expect ns 0 '"noscript":1'
printf '<!doctype html><base href="https://example.invalid/"><script src="b.js"></script>' >"$D/base.html"
run_expect base 0 '"base":1'
printf '<!doctype html><script>x()</script attr="1">' >"$D/mal.html"
run_expect mal 0 '"malformed_script_end":1'
printf '<!doctype html><script>x()' >"$D/unc.html"
run_expect unc 0 '"unclosed_script":1'
printf '<button onclick="doIt()">hi</button>' >"$D/ev.html"
run_expect ev 0 '"event_attr":1'
printf '<a href="javascript:void(0)">hi</a>' >"$D/jsu.html"
run_expect jsu 0 '"js_url":1'
printf '<object data="x.swf"></object>' >"$D/obj.html"
run_expect obj 0 '"object_embed":1'
printf '<iframe srcdoc="<script>alert(1)</script>"></iframe>' >"$D/srcdoc.html"
run_expect srcdoc 0 '"iframe_srcdoc":1'
printf '<webview src="https://example.invalid/"></webview>' >"$D/wv.html"
run_expect wv 0 '"webview":1'
printf '<meta http-equiv="refresh" content="0;url=other.html">' >"$D/mref.html"
run_expect mref 0 '"meta_refresh":1'

# 10. Missing file fails closed (resource, rc=2)
rc=0
"$GATE" "$D/missing.html" >"$D/miss.json" || rc=$?
[ "$rc" -eq 2 ] || fail "missing: rc=$rc want=2"
grep -Fq '"status":"resource","coverage":false,"candidates":[]' "$D/miss.json" || fail "missing output"

# 11. Oversized (> 4 MiB) input fails closed (resource, rc=2)
dd if=/dev/zero bs=1024 count=4097 2>/dev/null | tr '\000' ' ' >"$D/big.html"
rc=0
"$GATE" "$D/big.html" >"$D/big.json" || rc=$?
[ "$rc" -eq 2 ] || fail "big: rc=$rc want=2"
grep -Fq '"status":"resource","coverage":false,"candidates":[]' "$D/big.json" || fail "big output"

# 12. All WHATWG UTF-16LE/BE aliases fail charset_safe even on single meta tag
for alias in utf-16 utf-16le utf-16be ucs-2 csunicode iso-10646-ucs-2 unicode unicodefeff unicodefffe; do
  printf '<!doctype html><meta charset="%s"><script src="a.js"></script>' "$alias" >"$D/alias_$alias.html"
  run_expect "alias_$alias" 0 \
    '"charset_safe":0,"meta_charset_count":1'
done

# 13. Invalid UTF-8 byte and C1 control byte in raw_value are escaped cleanly
printf '<!doctype html><script src="a\377\302\205b.js"></script>' >"$D/badutf8.html"
run_expect badutf8 0 \
  '"raw_value":"a\u00ff\u0085b.js"'

# 14. FIFO fails closed immediately via O_NONBLOCK without hanging (resource, rc=2)
mkfifo "$D/pipe.html"
rc=0
"$GATE" "$D/pipe.html" >"$D/pipe.json" || rc=$?
[ "$rc" -eq 2 ] || fail "pipe: rc=$rc want=2"
grep -Fq '"status":"resource","coverage":false,"candidates":[]' "$D/pipe.json" || fail "pipe output"

echo 'PASS: electron_lexbor_gate_test.sh'
