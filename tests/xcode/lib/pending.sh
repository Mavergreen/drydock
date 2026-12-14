# platform: host-agnostic
# Sourced, after FX names the fixtures directory. pending NAME: 0 when FX/PENDING lists NAME, a settings fixture whose
# goldens no comparison test reads yet: its capture is planned or new, and the lift that compares it takes it off.
pending() { grep -qxF -e "$1" "$FX/PENDING" 2>/dev/null; }
# pending_flags FIXTURE/golden.flags.T.L.txt: 0 when FX/PENDING-FLAGS lists it, a compile line of a fixture the other
# tests read whose arguments wait on a later lift; flags_test requires flags still refuse it.
pending_flags() { grep -qxF -e "$1" "$FX/PENDING-FLAGS" 2>/dev/null; }
# lay_copy NAME: fixture NAME copied to $T/w/NAME, or to $T/w/NAME/DIR when its capture.txt says `under DIR`, as
# scripts/xcode-goldens.sh copies it; W its real path, and B its build directory, $B0 or $B0/DIR alike.
lay_copy() {
  _lu=$(sed -n 's/^under //p' "$FX/$1/capture.txt" 2>/dev/null)
  B=${B0:?}${_lu:+/$_lu}
  rm -rf "$T/w/$1"
  mkdir -p "$T/w${_lu:+/$1}" || return 1
  cp -R "$FX/$1" "$T/w/$1${_lu:+/$_lu}" || return 1
  W=$(cd -P "$T/w/$1${_lu:+/$_lu}" && pwd)
}
