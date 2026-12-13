# platform: host-agnostic -- guard malloc itself is macOS's
# Sourced, after T is the test's temp directory. With DRYDOCK_XCODE_GMALLOC=1, X becomes a wrapper running
# drydock-xcode under guard malloc, its banner dropped from stderr so stderr is the tool's own, and the test SKIPs
# (77) without /usr/lib/libgmalloc.dylib, and every limit is 10 times as long; otherwise nothing changes.
if [ "${DRYDOCK_XCODE_GMALLOC:-}" = 1 ]; then
  [ -f /usr/lib/libgmalloc.dylib ] || { echo "SKIP: no /usr/lib/libgmalloc.dylib"; exit 77; }
  cat >"$T/x-gmalloc" <<EOF
#!/bin/sh
e=\$(mktemp "$T/gmalloc.XXXXXX") || exit 1
rc=0
DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib MALLOC_STRICT_SIZE=1 "$X" "\$@" 2>"\$e" || rc=\$?
sed '/^GuardMalloc\[/d' "\$e" >&2
rm -f "\$e"
exit \$rc
EOF
  chmod +x "$T/x-gmalloc" || exit 1
  X=$T/x-gmalloc DRYDOCK_XCODE_LIMIT_SCALE=10
fi
