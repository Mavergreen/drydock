#!/bin/sh
# platform: host-agnostic -- clang22 builds Mach-O fixtures; the addon reader never runs them.
set -eu
: "${DRYDOCK_ELECTRON_ADDON_DRIVER:?CTest names the built driver}"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/electron-addon.XXXXXX")
passed=
trap 'rc=$?; rm -rf "$T"; [ "$rc" -ne 0 ] || [ -n "$passed" ] || rc=1; exit $rc' EXIT
. "$ROOT/tests/lib/toolchain.sh"

cat > "$T/napi3.c" <<'E'
extern void napi_create_string_utf8(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { napi_create_string_utf8(); }
__attribute__((visibility("default"))) int node_api_module_get_api_version_v1(void) { return 3; }
E
cat > "$T/napi8.c" <<'E'
extern void napi_create_string_utf8(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { napi_create_string_utf8(); }
E
cat > "$T/mixed.c" <<'E'
extern void napi_create_string_utf8(void);
extern void uv_async_init(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { napi_create_string_utf8(); uv_async_init(); }
E
cat > "$T/ssl.c" <<'E'
extern void SSL_new(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { SSL_new(); }
E
cat > "$T/lookup.c" <<'E'
extern void napi_create_string_utf8(void);
extern void *dlsym(void *, const char *);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { napi_create_string_utf8(); (void)dlsym(0, "napi_create_string_utf8"); }
E
cat > "$T/mod137.c" <<'E'
extern void uv_async_init(void);
__attribute__((visibility("default"))) void node_register_module_v137(void) { uv_async_init(); }
E
cat > "$T/mod145.c" <<'E'
extern void uv_async_init(void);
__attribute__((visibility("default"))) void node_register_module_v145(void) { uv_async_init(); }
E
cat > "$T/branch.c" <<'E'
extern void napi_create_string_utf8(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { napi_create_string_utf8(); }
__attribute__((visibility("default"))) int node_api_module_get_api_version_v1(void) {
    volatile int x = 3;
    if (x) return 3;
    return 8;
}
E
cat > "$T/malloc.c" <<'E'
extern void napi_create_string_utf8(void);
extern void *malloc(unsigned long);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { napi_create_string_utf8(); (void)malloc(4); }
E
cat > "$T/old.c" <<'E'
extern void node_module_register(void *);
__attribute__((constructor)) static void init(void) { node_module_register(0); }
E
cat > "$T/weak.c" <<'E'
extern void napi_create_string_utf8(void);
extern void never_exported(void) __attribute__((weak_import));
__attribute__((visibility("default"))) void napi_register_module_v1(void) {
    napi_create_string_utf8();
    if (never_exported) never_exported();
}
E
cat > "$T/static.c" <<'E'
extern void napi_create_string_utf8(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { napi_create_string_utf8(); }
__attribute__((visibility("default"))) void _ZNSt3__1fixture(void) {}
E
cat > "$T/static_hidden.c" <<'E'
extern void napi_create_string_utf8(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) { napi_create_string_utf8(); }
static __attribute__((used)) void _ZNSt3__1fixture(void) {}
E
cat > "$T/plain.c" <<'E'
int plain_library(void) { return 1; }
E
cat > "$T/tiny.c" <<'E'
void SSL_new(void) {}
void uv_async_init(void) {}
E
cat > "$T/linked_missing.c" <<'E'
extern void napi_create_string_utf8(void);
extern void SSL_new(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) {
    napi_create_string_utf8(); SSL_new();
}
E
cat > "$T/linked_mixed.c" <<'E'
extern void napi_create_string_utf8(void);
extern void uv_async_init(void);
extern void node_module_register(void *);
__attribute__((visibility("default"))) void napi_register_module_v1(void) {
    napi_create_string_utf8(); uv_async_init(); node_module_register(0);
}
E
cat > "$T/loader.c" <<'E'
void SSL_new(void) {}
int main(void) { return 0; }
E
cat > "$T/exe_ordinal.c" <<'E'
extern void napi_create_string_utf8(void);
extern void SSL_new(void);
__attribute__((visibility("default"))) void napi_register_module_v1(void) {
    napi_create_string_utf8(); SSL_new();
}
E
for fixture in napi3 napi8 mixed ssl lookup mod137 mod145 branch malloc old weak static static_hidden plain; do
  "$CC" -bundle -undefined dynamic_lookup -o "$T/$fixture.node" "$T/$fixture.c"
done
"$CC" -dynamiclib -install_name @rpath/libtiny.dylib -o "$T/libtiny.dylib" "$T/tiny.c"
"$CC" -bundle -undefined dynamic_lookup -o "$T/linked_missing.node" "$T/linked_missing.c" "$T/libtiny.dylib"
"$CC" -bundle -undefined dynamic_lookup -o "$T/linked_mixed.node" "$T/linked_mixed.c" "$T/libtiny.dylib"
"$CC" -o "$T/loader" "$T/loader.c"
"$CC" -bundle -undefined dynamic_lookup -bundle_loader "$T/loader" -o "$T/exe_ordinal.node" \
  "$T/exe_ordinal.c" "$T/libtiny.dylib"

run() {
  name=$1 thin=$2; shift 2
  "$DRYDOCK_ELECTRON_ADDON_DRIVER" "$ROOT/reference/electron" \
    "$ROOT/reference/loads/floor.tsv" "$ROOT/reference/loads/exports.tsv.gz" 24 \
    "$T/$thin.node" "$@" > "$T/$name.out"
}
fails=0
has() {
  if ! grep -Fqx "$2" "$T/$1.out"; then
    echo "FAIL $1: expected $2"
    cat "$T/$1.out"
    fails=$((fails + 1))
  fi
}
not_has() {
  if grep -Fqx "$2" "$T/$1.out"; then
    echo "FAIL $1: unexpected $2"
    fails=$((fails + 1))
  fi
}
run napi3 napi3
has napi3 kind=napi
has napi3 napi=3
run napi8 napi8
has napi8 kind=napi
has napi8 napi=8
run mixed mixed
has mixed kind=refused
has mixed refused=_uv_async_init
run ssl ssl
has ssl kind=refused
has ssl refused=_SSL_new
run lookup lookup /usr/lib/libSystem.B.dylib
has lookup kind=napi
has lookup dlopen=1
run mod137 mod137
has mod137 kind=modules
has mod137 modules=137
run mod145 mod145
has mod145 kind=modules
has mod145 modules=145
run branch branch
has branch kind=unreadable
not_has branch 'why=not implemented'
run malloc malloc /usr/lib/libSystem.B.dylib
has malloc kind=napi
run old old
has old kind=unreadable
not_has old 'why=not implemented'
run weak weak
has weak kind=napi
has weak refused=
run system napi3 /usr/lib/libc++.1.dylib
has system cxx=system
run libcxx22 napi3 /usr/local/mavergreen/libcxx22/lib/libc++.1.dylib
has libcxx22 cxx=libcxx22
run several napi3 /usr/lib/libc++.1.dylib /usr/local/mavergreen/libcxx22/lib/libc++.1.dylib
has several cxx=several
run static static
has static cxx=static
run static_hidden static_hidden
has static_hidden cxx=static
run plain plain
has plain kind=not-addon
run linked_missing linked_missing
has linked_missing kind=napi
run linked_mixed linked_mixed "@rpath/libtiny.dylib=$T/libtiny.dylib"
has linked_mixed kind=refused
has linked_mixed refused=_node_module_register
run exe_ordinal exe_ordinal "@rpath/libtiny.dylib=$T/libtiny.dylib"
has exe_ordinal kind=refused
has exe_ordinal refused=_SSL_new
[ "$fails" -eq 0 ] || exit 1
passed=1
echo 'PASS: electron_addon_test.sh'
