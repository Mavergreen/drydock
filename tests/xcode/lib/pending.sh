# platform: host-agnostic
# Sourced, after FX names the fixtures directory; project_set and lay_copy need X (drydock-xcode) and T (the test's
# directory) too. pending NAME: 0 when FX/PENDING lists NAME, a settings fixture whose
# goldens no comparison test reads yet: its capture is planned or new, and the lift that compares it takes it off.
pending() { grep -qxF -e "$1" "$FX/PENDING" 2>/dev/null; }
# pending_flags FIXTURE/golden.flags.T.L.txt: 0 when FX/PENDING-FLAGS lists it, a compile line of a fixture the other
# tests read whose arguments wait on a later lift; flags_test requires flags still refuse it.
pending_flags() { grep -qxF -e "$1" "$FX/PENDING-FLAGS" 2>/dev/null; }
# lay_copy NAME: fixture NAME copied to $T/w/NAME, or to $T/w/NAME/DIR when its capture.txt says `under DIR`, as
# scripts/xcode-goldens.sh copies it, with its overrides laid (lay_overrides); W its real path, and B its build
# directory, $B0 or $B0/DIR alike.
lay_copy() {
  _lu=$(sed -n 's/^under //p' "$FX/$1/capture.txt" 2>/dev/null)
  B=${B0:?}${_lu:+/$_lu}
  rm -rf "$T/w/$1"
  mkdir -p "$T/w${_lu:+/$1}" || return 1
  cp -R "$FX/$1" "$T/w/$1${_lu:+/$_lu}" || return 1
  W=$(cd -P "$T/w/$1${_lu:+/$_lu}" && pwd) && lay_overrides "$1"
}
# configs NAME: the configurations fixture NAME's capture.txt names, one per line, in order (the first the one
# built): the words of its `configurations` line, or each `configuration` line whole, a name holding a space.
configs() {
  sed -n 's/^configurations //p' "$FX/$1/capture.txt" | tr ' ' '\n' | grep .
  sed -n 's/^configuration //p' "$FX/$1/capture.txt"
}
# overrides NAME: the `override NAME=VALUE` lines of fixture NAME's capture.txt, NAME=VALUE one per line: settings
# the capture passed on the command line of its -showBuildSettings and build.
overrides() { sed -n 's/^override //p' "$FX/$1/capture.txt" 2>/dev/null; }
# project_set W LINES: the project-level configurations of W's project set LINES (pbxproj text, \n-separated, which
# awk -v makes newlines).
project_set() {
  "$X" plist-dump "$1/project.xcodeproj/project.pbxproj" >"$T/dump" || return 1
  awk -F'\t' '
    $1 == "rootObject" { root = $3 }
    { v[$1] = $3 }
    END {
      list = v["objects/" root "/buildConfigurationList"]
      for (i = 0; ("objects/" list "/buildConfigurations/" i) in v; i++) print v["objects/" list "/buildConfigurations/" i]
    }' "$T/dump" >"$T/pcfg" || return 1
  [ -s "$T/pcfg" ] || return 1
  awk -v ids="$(tr '\n' ' ' <"$T/pcfg")" -v lines="$2" '
    BEGIN { n = split(ids, id, " "); for (i = 1; i <= n; i++) want[id[i]] = 1; nl = split(lines, l, "\n") }
    ($1 in want) && /= \{$/ { on = 1 }
    on && /buildSettings = \{/ {
      print
      for (i = 1; i <= nl; i++) print "\t\t\t\t" l[i]
      on = 0; done++; next
    }
    { print }
    END { if (done != n) exit 1 }' "$1/project.xcodeproj/project.pbxproj" >"$T/pbx" || return 1
  cp "$T/pbx" "$1/project.xcodeproj/project.pbxproj"
}
# lay_overrides NAME: each of fixture NAME's overrides set in its copy at W's project level. A command-line setting
# is above every level, so the project's level stands for it only where no level of the fixture assigns NAME (its
# project.pbxproj and .xcconfig files): 1 otherwise, as the copy could not be built as the capture built it.
lay_overrides() {
  overrides "$1" >"$T/povr" || return 1
  while IFS= read -r _o; do
    [ -n "$_o" ] || continue
    _on=${_o%%=*}
    if grep -qE "(^|[^A-Za-z0-9_])$_on( |\\[|\")" "$W/project.xcodeproj/project.pbxproj" ||
      [ -n "$(find "$W" -name '*.xcconfig' -exec grep -lE "^[[:space:]]*$_on[[:space:]]*(=|\\[)" {} +)" ]; then
      echo "lay_overrides: $1 assigns $_on, which its override sets above every level" >&2
      return 1
    fi
    project_set "$W" "$_on = ${_o#*=};" || return 1
  done <"$T/povr"
}
