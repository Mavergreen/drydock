#!/bin/sh
# platform: host-agnostic -- reads ctest's own timings; a hint, so it never fails
#   usage: slow-label-hint.sh BUILD_DIR
#   Names each test whose average in BUILD_DIR's Testing/Temporary/CTestCostData.txt is over 120 s and that lacks
#   the slow label, which the x86_64-quick preset leaves out. Timing is the host's, so this is a prompt, not a test.
set -u
d=${1:?usage: slow-label-hint.sh BUILD_DIR}
cost="$d/Testing/Temporary/CTestCostData.txt"
[ -f "$cost" ] || { echo "slow-label-hint: no CTestCostData.txt in $d yet: run the suite once"; exit 0; }
if [ -n "${CTEST:-}" ]; then ct=$CTEST
elif command -v shipyard-ctest > /dev/null 2>&1; then ct=shipyard-ctest
else ct=ctest; fi
listed=$("$ct" --test-dir "$d" -N -L slow 2>&1) ||
  { echo "slow-label-hint: could not list the slow tests in $d with $ct:"; printf '%s\n' "$listed" | sed 's/^/  /'; exit 0; }
slow=$(printf '%s\n' "$listed" | sed -n 's/^ *Test *#[0-9]*: //p')
awk '$0 == "---" { exit } NF == 3 && $3 > 120 { printf "%s %d\n", $1, $3 }' "$cost" | while read -r t s; do
  printf '%s\n' "$slow" | grep -qxF "$t" || echo "label slow? $t averages $s s"
done
exit 0
