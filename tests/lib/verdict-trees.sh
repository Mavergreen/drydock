# platform: host-agnostic -- the trees behind tests/fixtures/verdict's zips, built with clang22 (toolchain.sh's $CC):
#   tests/fixtures/walk/make.sh zips them, and tests/verdict_loads_test.sh builds the same trees to judge as directories.
# Sourced, after tests/lib/toolchain.sh; each function builds into a directory that must not exist yet.

VT_FF=-mmacosx-version-min=10.9

# vt_system DIR: a stub libSystem under its real install name, DIR/libSystem.B.dylib, to link against.
vt_system() {
  mkdir -p "$1" || return 1
  cat >"$1/sys.c" <<'EOF'
int puts(const char *s) { return 0; }
int clock_gettime(int c, void *t) { return 0; }
int getentropy(void *b, unsigned long n) { return 0; }
void binder(void) __asm__("dyld_stub_binder");
void binder(void) {}
EOF
  "$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name /usr/lib/libSystem.B.dylib -o "$1/libSystem.B.dylib" "$1/sys.c"
}

# vt_stub SYS OUT INSTALL_NAME FN [LINK...]: a dylib defining int FN(void), linked to the stub libSystem in SYS.
vt_stub() {
  _sys=$1 _out=$2 _inst=$3 _fn=$4
  shift 4
  printf 'int %s(void) { return 1; }\n' "$_fn" >"$_out.c" || return 1
  "$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name "$_inst" -o "$_out" "$_out.c" "$@" "$_sys/libSystem.B.dylib" \
    && rm -f "$_out.c"
}

# The parity table: a load of t/bin/x, then its status with the directory holding t read from the host, confined to
# it (confine_resolve), and read by name (the verdict's lookup), as a directory or as a zip of t. A link cycle, a
# chain of more links than the budget, and a path through more of them are each a cycle all three ways; only a link
# that leads out is outside. A path counts every link the kernel crosses: pl and a 31-link chain are 32, found; pl
# and a 32-link chain are 33, refused (10.9.5: "stat() failed with errno=62"). @fold: as the host's volume compares case; the lookup finds a name differing only in
# case, flagged. 10.9.5's dyld loaded a path through 32
# links and refused one through 33 ("stat() failed with errno=62").
VT_PARITY='@loader_path/../lib/plain.dylib found found
@loader_path/../lib/alias.dylib found found
@loader_path/../ldir/../dot.dylib found found
@loader_path/../lib/sub/../plain2.dylib found found
@rpath/rp.dylib found found
@executable_path/../lib/ex.dylib found found
@loader_path/../lib/up.dylib outside outside
@loader_path/../lib/abs.dylib outside outside
@loader_path/../../../far.dylib outside outside
@loader_path/../lib/gone.dylib missing missing
@loader_path/../lib/dang.dylib missing missing
@loader_path/../lib/cyc.dylib cycle cycle
@loader_path/../lib/chain.dylib cycle cycle
@loader_path/../h/l1/../l2/../l3/../l4/../l5/../l6/../l7/../l8/../l9/../l10/../l11/../l12/../l13/../l14/../l15/../l16/../l17/../l18/../l19/../l20/../l21/../l22/../l23/../l24/../l25/../l26/../l27/../l28/../l29/../l30/../l31/../l32/hop32.dylib found found
@loader_path/../h/l1/../l2/../l3/../l4/../l5/../l6/../l7/../l8/../l9/../l10/../l11/../l12/../l13/../l14/../l15/../l16/../l17/../l18/../l19/../l20/../l21/../l22/../l23/../l24/../l25/../l26/../l27/../l28/../l29/../l30/../l31/../l32/../l33/hop.dylib cycle cycle
@loader_path/../lib/pl/c31.dylib found found
@loader_path/../lib/pl/c32.dylib cycle cycle
@loader_path/../lib/Fold.dylib @fold found-folded'

# vt_parity SYS DIR: DIR/t, whose bin/x makes every load of VT_PARITY, each a dylib of its own install name.
vt_parity() {
  _sys=$1 _base=$2 _d=$2/t
  mkdir -p "$_d/bin" "$_d/lib/sub" "$_d/lib/rr" "$_base/stubs" || return 1
  printf 'kept\n' >"$_d/lib/sub/keep.txt"
  _links= _calls= _decls= _k=0
  _ifs=$IFS; IFS='
'
  for _row in $VT_PARITY; do
    IFS=$_ifs
    set -- $_row
    _k=$((_k + 1))
    vt_stub "$_sys" "$_base/stubs/s$_k.dylib" "$1" "s$_k" || return 1
    _links="$_links $_base/stubs/s$_k.dylib"
    _decls="${_decls}int s$_k(void); "
    _calls="$_calls + s$_k()"
  done
  IFS=$_ifs
  printf '%s\nint main(void) { return 0%s; }\n' "$_decls" "$_calls" >"$_base/stubs/x.c"
  "$CC" $VT_FF -nodefaultlibs -o "$_d/bin/x" "$_base/stubs/x.c" $_links -rpath @loader_path/../rdir "$_sys/libSystem.B.dylib" \
    || return 1
  cp "$_base/stubs/s1.dylib" "$_d/lib/plain.dylib"
  cp "$_base/stubs/s2.dylib" "$_d/lib/real-alias.dylib"
  ln -s real-alias.dylib "$_d/lib/alias.dylib"
  cp "$_base/stubs/s3.dylib" "$_d/lib/dot.dylib"
  ln -s lib/sub "$_d/ldir"
  cp "$_base/stubs/s4.dylib" "$_d/lib/plain2.dylib"
  cp "$_base/stubs/s5.dylib" "$_d/lib/rr/rp.dylib"
  ln -s lib/rr "$_d/rdir"
  cp "$_base/stubs/s6.dylib" "$_d/lib/ex.dylib"
  ln -s ../../../outside.dylib "$_d/lib/up.dylib"
  ln -s /usr/lib/libSystem.B.dylib "$_d/lib/abs.dylib"
  ln -s nope.dylib "$_d/lib/dang.dylib"
  ln -s cyc.dylib "$_d/lib/cyc.dylib"
  mkdir -p "$_d/lib/ch"
  ln -s ch/c1 "$_d/lib/chain.dylib"
  _c=1
  while [ $_c -lt 40 ]; do ln -s c$((_c + 1)) "$_d/lib/ch/c$_c"; _c=$((_c + 1)); done
  cp "$_base/stubs/s13.dylib" "$_d/lib/chain-real.dylib"
  ln -s ../chain-real.dylib "$_d/lib/ch/c40"
  mkdir -p "$_d/h/d"
  _c=1
  while [ $_c -le 33 ]; do ln -s d "$_d/h/l$_c"; _c=$((_c + 1)); done
  cp "$_base/stubs/s14.dylib" "$_d/h/d/hop32.dylib"
  cp "$_base/stubs/s15.dylib" "$_d/h/d/hop.dylib"
  cp "$_base/stubs/s18.dylib" "$_d/lib/fold.dylib"
  # pl -> pd, then chains of 31 and 32 links in pd (and one of 33, for the walk): 32 and 33 links through pl
  mkdir -p "$_d/lib/pd/k"
  ln -s pd "$_d/lib/pl"
  for _n in 31 32 33; do
    ln -s k/c${_n}x1 "$_d/lib/pd/c$_n.dylib"
    _c=1
    while [ $_c -lt $((_n - 1)) ]; do ln -s c${_n}x$((_c + 1)) "$_d/lib/pd/k/c${_n}x$_c"; _c=$((_c + 1)); done
    ln -s ../r$_n.dylib "$_d/lib/pd/k/c${_n}x$_c"
  done
  cp "$_base/stubs/s16.dylib" "$_d/lib/pd/r31.dylib"
  cp "$_base/stubs/s17.dylib" "$_d/lib/pd/r32.dylib"
  cp "$_base/stubs/s17.dylib" "$_d/lib/pd/r33.dylib"
  rm -rf "$_base/stubs"
}

# vt_app_links SYS DIR: DIR/X.app, a framework whose Versions/Current and F are links, loaded as @rpath/F.framework/F.
vt_app_links() {
  _sys=$1 _f=$2/X.app/Contents/Frameworks/F.framework
  mkdir -p "$2/X.app/Contents/MacOS" "$_f/Versions/A" || return 1
  vt_stub "$_sys" "$_f/Versions/A/F" @rpath/F.framework/F f || return 1
  ln -s A "$_f/Versions/Current"
  ln -s Versions/Current/F "$_f/F"
  printf 'int f(void);\nint main(void) { return f(); }\n' >"$2/x.c"
  "$CC" $VT_FF -nodefaultlibs -o "$2/X.app/Contents/MacOS/x" "$2/x.c" "$_f/Versions/A/F" \
    -rpath @executable_path/../Frameworks "$_sys/libSystem.B.dylib" && rm -f "$2/x.c"
}

# vt_jni SYS DIR: DIR/lib/libj.jnilib, loading @loader_path/libdep.dylib (DIR/lib/libdep.dylib) and the JVM's
# @executable_path/../lib/server/libjvm.dylib, which DIR does not hold; and DIR/J, a stub JVM: J/bin/java and that
# libjvm.dylib.
vt_jni() {
  _sys=$1
  mkdir -p "$2/lib" "$2/J/bin" "$2/J/lib/server" || return 1
  vt_stub "$_sys" "$2/lib/libdep.dylib" @loader_path/libdep.dylib dep || return 1
  vt_stub "$_sys" "$2/J/lib/server/libjvm.dylib" @executable_path/../lib/server/libjvm.dylib jvm || return 1
  printf 'int dep(void);\nint jvm(void);\nint jni(void) { return dep() + jvm(); }\n' >"$2/j.c"
  "$CC" $VT_FF -nodefaultlibs -dynamiclib -install_name @loader_path/libj.jnilib -o "$2/lib/libj.jnilib" "$2/j.c" \
    "$2/lib/libdep.dylib" "$2/J/lib/server/libjvm.dylib" "$_sys/libSystem.B.dylib" || return 1
  printf 'int main(void) { return 0; }\n' >"$2/java.c"
  "$CC" $VT_FF -nodefaultlibs -o "$2/J/bin/java" "$2/java.c" "$_sys/libSystem.B.dylib" && rm -f "$2/j.c" "$2/java.c"
}

# vt_misaligned_chain SYS DIR: DIR/libmis.dylib, linked with chained fixups, whose two rebases sit at 4 mod 8 in a
# packed struct, so a chain walk loads and stores its 8-byte pointers at file offsets no 8-byte load may assume.
vt_misaligned_chain() {
  mkdir -p "$2" || return 1
  cat >"$2/m.c" <<'C'
int g(void) { return 1; }
struct __attribute__((packed, aligned(4))) s { int a; void *p; int (*f)(void); };
struct s v = { 7, &v, g };
C
  "$CC" -mmacosx-version-min=12.0 -Wl,-fixup_chains -nodefaultlibs -dynamiclib -install_name @rpath/libmis.dylib \
    -o "$2/libmis.dylib" "$2/m.c" "$1/libSystem.B.dylib" && rm -f "$2/m.c"
}
