#!/bin/sh
# platform: host-agnostic
# End-to-end verification using ONLY built in-tree vendored gates
# (drydock-lexbor-gate + drydock-oxc-gate) and electron_e2e_test.
set -eu

LXB="${DRYDOCK_LEXBOR_GATE:-}"
OXC="${DRYDOCK_OXC_GATE:-}"
E2E="${DRYDOCK_E2E_TEST:-}"
DUMP="${DRYDOCK_VEND_E2E_DUMP:-}"

[ -n "$LXB" ] && [ -x "$LXB" ] || { echo "DRYDOCK_LEXBOR_GATE must point to drydock-lexbor-gate" >&2; exit 2; }
[ -n "$OXC" ] && [ -x "$OXC" ] || { echo "DRYDOCK_OXC_GATE must point to drydock-oxc-gate" >&2; exit 2; }
[ -n "$E2E" ] && [ -x "$E2E" ] || { echo "DRYDOCK_E2E_TEST must point to electron_e2e_test" >&2; exit 2; }

D="$(mktemp -d "${TMPDIR:-/tmp}/drydock-vend-e2e.XXXXXX")"
passed=
trap 'rc=$?; rm -rf "${D:?}"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT INT TERM
APP="$D/appjson"
mkdir -p "$APP"

fail() { echo "FAIL: $*" >&2; exit 1; }

# 1. Core cross-host/resolver fixtures
printf '<!doctype html><meta charset="utf-8"><script src="helper.js"></script>\n' >"$D/here.html"
printf "let o=require;{let require=o;require('__missing__');}\n" >"$D/main.js"
printf "import('./missing.js');\n" >"$D/main.mjs"
printf "require.resolve('./noext',{paths:['.']});\n" >"$D/e4_entry.js"
printf "eval('1');(0,eval)('2');globalThis.eval('3');new Function('return 1');window.Function('return 2');with(o){a;}require(dyn);module.require('a');process.mainModule.require('b');globalThis.require('c');\n" >"$D/hazards.js"

"$LXB" "$D/here.html" >"$D/page.json"
"$OXC" "$D/main.js" script >"$D/cjs.json"
"$OXC" "$D/main.mjs" module >"$D/esm.json"
"$OXC" "$D/e4_entry.js" script >"$D/ropts.json"
"$OXC" "$D/hazards.js" script >"$D/haz.json"

# 2. Multi-file synthetic app fixture
printf '<!doctype html><meta charset="utf-8"><script src="helper.js"></script><script>window.__inline=1;</script>\n' >"$D/a_index.html"
printf "const h=require('./helper');require.resolve('./helper',{paths:['.']});eval('1');\n" >"$D/a_main.js"
printf "window.__preload=require('./helper');\n" >"$D/a_preload.js"
printf "module.exports={ok:true};\n" >"$D/a_helper.js"
printf "importScripts('./helper.js');\n" >"$D/a_worker.js"

"$LXB" "$D/a_index.html" >"$APP/index.json"
"$OXC" "$D/a_main.js" script >"$APP/main.json"
"$OXC" "$D/a_preload.js" script >"$APP/preload.json"
"$OXC" "$D/a_helper.js" script >"$APP/helper.json"
"$OXC" "$D/a_worker.js" script >"$APP/worker.json"

# 3. Verify charset_safe gating (NOT prescan_valid_utf8 alone) on single utf-16 meta
printf '<!doctype html><meta charset="utf-16"><script src="a.js"></script>' >"$D/utf16.html"
"$LXB" "$D/utf16.html" >"$D/utf16.json"
grep -Fq '"prescan":"UTF-8","prescan_valid_utf8":1' "$D/utf16.json" || fail "utf16: expected HTML5 prescan UTF-8"
grep -Fq '"charset_safe":0,"meta_charset_count":1' "$D/utf16.json" || fail "utf16: expected charset_safe:0"
grep -Fq '"coverage":false' "$D/utf16.json" || fail "utf16: expected coverage:false"

# 4. Verify 2 MiB + 1 JS is refused with rc=2 resource
dd if=/dev/zero bs=1024 count=2048 2>/dev/null | tr '\000' 'a' >"$D/over_2m.js"
printf ';' >>"$D/over_2m.js"
[ "$(wc -c <"$D/over_2m.js" | tr -d ' ')" -eq 2097153 ] || fail "over_2m: bad size"
rc=0
"$OXC" "$D/over_2m.js" script >"$D/over_2m.json" || rc=$?
[ "$rc" -eq 2 ] || fail "over_2m: rc=$rc want=2"
[ "$(cat "$D/over_2m.json")" = '{"status":"resource","sites":[]}' ] || fail "over_2m: unexpected $(cat "$D/over_2m.json")"

# 5. Verify FIFO and non-UTF-8 PARSER_MAX_BYTES fail closed immediately
mkfifo "$D/pipe.js"
rc=0
"$OXC" "$D/pipe.js" script >"$D/pipe.json" || rc=$?
[ "$rc" -eq 2 ] || fail "oxc fifo: rc=$rc want=2"
[ "$(cat "$D/pipe.json")" = '{"status":"resource","sites":[]}' ] || fail "oxc fifo: unexpected $(cat "$D/pipe.json")"

rc=0
PARSER_MAX_BYTES="$(printf '\377\376')" "$OXC" "$D/main.js" script >"$D/bad_env.json" || rc=$?
[ "$rc" -eq 2 ] || fail "oxc bad_env: rc=$rc want=2"
[ "$(cat "$D/bad_env.json")" = '{"status":"resource","sites":[]}' ] || fail "oxc bad_env: unexpected $(cat "$D/bad_env.json")"

# 6. Feed live gate outputs into electron_e2e_test (asserts zero false edges_complete=1 & digest determinism)
DRYDOCK_E2E_PAGE_JSON="$D/page.json" \
DRYDOCK_E2E_CJS_JSON="$D/cjs.json" \
DRYDOCK_E2E_ESM_JSON="$D/esm.json" \
DRYDOCK_E2E_RESOLVE_OPTS_JSON="$D/ropts.json" \
DRYDOCK_E2E_HAZARDS_JSON="$D/haz.json" \
DRYDOCK_E2E_APP_JSON_DIR="$APP" \
"$E2E"

# 7. Optional deterministic dump for byte-for-byte cross-host parity checks
if [ -n "$DUMP" ]; then
  {
    for f in page.json cjs.json esm.json ropts.json haz.json utf16.json over_2m.json pipe.json bad_env.json; do
      printf '=== %s ===\n' "$f"
      cat "$D/$f"
    done
    for f in index.json main.json preload.json helper.json worker.json; do
      printf '=== app/%s ===\n' "$f"
      cat "$APP/$f"
    done
  } >"$DUMP"
fi

passed=1
echo 'PASS: electron_vendored_e2e_test.sh'
