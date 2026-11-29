# platform: macOS-only -- the pinned clang22's libclang over the pinned SDKs, as objc-reference-rebuild-test.sh has them
# spec: scripts/objc-reference-set.sh header -- exclusion_check SCRIPTS RECIPE PREFIX WORK: every header-exclusion whose
#       reason is a parse failure is appended to its unit's own translation unit (unit-include, unit-context, then the
#       unit's headers, as build parses it) and parsed; the stated reason must end with its first error's message
#       (less any [-W...] tag, a closing parenthesis allowed after it). A reason ending "not a system library API"
#       states ownership and is not parsed. SCRIPTS is a staged scripts directory. Prints one line per exclusion that
#       parses or whose reason does not end with its first error; returns 1 if any.
exclusion_check() {
  ec_s=$1 ec_r=$2 ec_p=$3 ec_w=$4
  mkdir -p "$ec_w/jobs" || return 1
  : >"$ec_w/all"
  for ec_side in floor newer; do
    ec_arch=$(awk -v k="$ec_side-sdk-arch" '$1 == k { print $2 }' "$ec_r")
    ec_sdk=$(sh "$ec_s/fetch_sdk.sh" --arch "$ec_arch") || return 1
    ec_t=$(awk -v k="$ec_side-parse-target" '$1 == k { print $2 }' "$ec_r")
    [ -n "$ec_t" ] || ec_t=x86_64-apple-macos10.9
    sh "$ec_s/objc-reference-set.sh" units --recipe "$ec_r" --owners "$ec_w/$ec_side.owners" "$ec_sdk" "$ec_side" \
      >"$ec_w/$ec_side.units" 2>"$ec_w/$ec_side.units.log" || return 1
    awk -v s="$ec_side" '$1 == "header-exclusion" && $2 == s && $0 !~ /not a system library API$/ { print $3 }' "$ec_r" |
      while IFS= read -r ec_h; do
        ec_u=$(awk -F '\t' -v h="$ec_h" '$1 == h { print $2; exit }' "$ec_w/$ec_side.owners")
        ec_n=$(($(wc -l <"$ec_w/all") + 1))
        printf '%s\t%s\t%s\n' "$ec_n" "$ec_side" "$ec_h" >>"$ec_w/all"
        {
          printf '%s\n' --clang-prefix "$ec_p" --sdk "$ec_sdk" --target "$ec_t"
          while read -r ec_k ec_ks ec_ku ec_v; do
            [ "$ec_ks" = "$ec_side" ] && [ "$ec_ku" = "$ec_u" ] || continue
            case "$ec_k" in unit-include) printf '%s\n' --include-dir "$ec_sdk/$ec_v" ;; unit-context) printf '%s\n' --header "$ec_sdk/$ec_v" ;; esac
          done <"$ec_r"
          for ec_x in $(awk -F '\t' -v u="$ec_u" '$1 == u && $3 == "parse" { print $4 }' "$ec_w/$ec_side.units") "$ec_h"; do
            printf '%s\n' --header "$ec_sdk/$ec_x"
          done
        } >"$ec_w/jobs/$ec_n.args"
      done
  done
  cat >"$ec_w/one.sh" <<EOF
n=\$1; set --; while IFS= read -r a; do set -- "\$@" "\$a"; done <"$ec_w/jobs/\$n.args"
rc=0; sh "$ec_s/objc-sdk-inventory.sh" "\$@" >/dev/null 2>"$ec_w/jobs/\$n.log" || rc=\$?
{ echo "\$rc"; grep -m1 'error: ' "$ec_w/jobs/\$n.log" | sed -e 's/^.*error: //' -e 's/ \[-W[^]]*\]\$//'; } >"$ec_w/jobs/\$n.first"
EOF
  cut -f1 "$ec_w/all" | xargs -P "${EXCLUSION_CHECK_JOBS:-8}" -n 1 sh "$ec_w/one.sh"
  ec_bad=0
  while IFS="$(printf '\t')" read -r ec_n ec_side ec_h; do
    ec_rc=$(sed -n 1p "$ec_w/jobs/$ec_n.first") ec_e=$(sed -n 2p "$ec_w/jobs/$ec_n.first")
    ec_why=$(awk -v s="$ec_side" -v h="$ec_h" '$1 == "header-exclusion" && $2 == s && $3 == h { print substr($0, length($1 $2 $3) + 4); exit }' "$ec_r")
    if [ "$ec_rc" = 0 ] && [ -z "$ec_e" ]; then echo "parses in its unit: $ec_side $ec_h"; ec_bad=1
    elif [ -z "$ec_e" ]; then echo "no first error (exit $ec_rc): $ec_side $ec_h"; ec_bad=1
    else case "$ec_why" in *"$ec_e" | *"$ec_e)") ;; *) printf 'reason does not end with its first error: %s %s\t%s\n' "$ec_side" "$ec_h" "$ec_e"; ec_bad=1 ;; esac
    fi
  done <"$ec_w/all"
  return "$ec_bad"
}
