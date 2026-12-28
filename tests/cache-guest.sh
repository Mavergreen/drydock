#!/bin/sh
# platform: macOS-only -- disposable 13F1911 guest only. Never run against the host.
set -eu
cd /Users/Shared/cache-study
test -f DISPOSABLE
test -x /usr/local/sbin/guest-macosx-shutdown
test "$(sw_vers -buildVersion)" = 13F1911
test "$(id -u)" != 0
phase=$1
dir=tests/patch/manifests
set -- "$dir/CoreFoundation.dpatch" "$dir/libarchive.2.dylib.dpatch" "$dir/libicucore.A.dylib.dpatch" "$dir/libxml2.2.dylib.dpatch" "$dir/libxslt.1.dylib.dpatch"
stamp() { date -u '+%FT%TZ'; sysctl -n kern.boottime; }
stamp
echo "phase $phase"
case "$phase" in
  check)
    for step in base apply rebuilt remove restored; do
      case "$step" in
        apply|remove) test ! -f "$step.incomplete" ;;
        *) test -f "$step.ok" ;;
      esac
      test "$(grep -c '^integrity ' "$step.report")" -eq 2
      test "$(grep -c '^coverage ' "$step.report")" -ge 8
      test "$(grep -c '^file ' "$step.report")" -eq 5
      if grep -E 'incomplete| different$' "$step.report"; then exit 1; fi
    done
    echo 'Measured cached images agree. Missing images, signer trust and independent review remain separate.'
    exit 0 ;;
  apply|remove)
    ./drydock-patch verify "$@" >verify.log 2>&1
    if test "$phase" = apply; then
      test -f base.ok
      command -v update_dyld_shared_cache
      touch attempted
    else
      test -f attempted
    fi
    sudo -n ./drydock-patch "$phase" "$@" >change.log 2>&1
    echo "$phase completed"
    stamp
    sudo -n update_dyld_shared_cache -force >rebuild.log 2>&1
    echo 'rebuild completed'
    case "$phase" in apply) state=result ;; remove) state=base ;; esac
    if /usr/bin/python -B tests/cache-layout.py "$state" >"$phase.report"; then
      cat "$phase.report"
    else
      echo 'pre-restart report incomplete'
      touch "$phase.incomplete"
    fi
    stamp
    exit 0 ;;
  base|restored) expected=base; memory=stock; state=base ;;
  rebuilt) expected=patched; memory=patched; state=result ;;
  *) exit 2 ;;
esac
./drydock-patch status "$@" >status.log 2>&1
test "$(grep -c " $expected " status.log)" -eq 5
echo "five files $expected"
for manifest do
  path=$(sed -n 's/^target //p' "$manifest")
  stat -f '%u %g %Sp %z %N' "$path" >>"$phase.meta"
  # Compare actual attributes separately from timestamps and file flags.
  stat -f '%f' "$path" >"$phase.$(basename "$path").flags"
  stat -f '%m' "$path" >"$phase.$(basename "$path").mtime"
  ls -lde "$path" >listing
  sed '1d' listing >"$phase.$(basename "$path").acl"
  xattr -lx "$path" >"$phase.$(basename "$path").xattrs"
  if test "$phase" = restored; then
    for field in flags mtime acl xattrs; do
      name=$(basename "$path")
      if cmp -s "base.$name.$field" "restored.$name.$field"; then
        echo "metadata $name $field same"
      else
        echo "metadata $name $field changed"
        if test "$field" = flags; then
          echo "flags $name $(cat "base.$name.flags") $(cat "restored.$name.flags")"
        fi
      fi
    done
  fi
done
if test "$phase" = restored; then
  cmp -s base.meta restored.meta && echo 'owner group mode size restored' || exit 1
  echo 'metadata comparison complete'
fi
/usr/bin/python -B tests/cache-layout.py "$state" >"$phase.report"
cat "$phase.report"
ok=1
for arch in x86_64 i386; do
  for manifest do
    if test "$arch" = i386; then
      VERSIONER_PYTHON_PREFER_32_BIT=yes /usr/bin/python -B tests/cache-memory.py "$manifest" >observation
    else
      /usr/bin/python -B tests/cache-memory.py "$manifest" >observation
    fi
    cat observation
    grep -q "^$arch " observation
    count=$(grep -c "^hunk $arch " "$manifest")
    grep -q " $memory=$((count-1)) " observation || ok=0
    grep -q ' other=0 header=1$' observation || ok=0
  done
done
test "$ok" = 1
stamp
touch "$phase.ok"
