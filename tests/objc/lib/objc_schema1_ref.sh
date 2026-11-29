# platform: host-agnostic -- awk and sed over the committed reference set
# spec: src/objc/reference.c load_runtime -- schema1_ref SRC DST: DST, the reference set SRC with its schema-2 floor
#       capture restated as schema 1 (closure unknown): no image-dep rows, each witness row's column 7 its class's root,
#       and of a class name more than one image defines only the definition in the first image by name. For the cases
#       objc-classification-test.sh and objc-provider-test.sh build on an unknown closure. The caller defines sha.
schema1_ref() {
  rm -rf "$2"; mkdir -p "$2"; cp "$1"/* "$2"/
  awk -F '\t' 'BEGIN {OFS = "\t"}
    NR == FNR { if ($1 == "class") { n[$2]++; def[$2, $6] = 1; if (!($2 in first) || $6 < first[$2]) { first[$2] = $6; root[$2] = $5 } } next }
    FNR == 1 { print "# objc-runtime 1"; next }
    $1 == "image-dep" { next }
    $1 == "class" && $6 != first[$2] { next }
    $1 == "witness" { if ($7 != first[$2]) next; $7 = root[$2] }
    $1 == "method" && n[$2] > 1 && $6 != first[$2] && (($2, $6) in def) { next }
    { print }' "$1/floor-runtime.tsv" "$1/floor-runtime.tsv" >"$2/floor-runtime.tsv"
  sed "s|\(\"name\": \"floor-runtime.tsv\", \"sha256\": \"\)[0-9a-f]*|\1$(sha "$2/floor-runtime.tsv")|" "$1/manifest.json" >"$2/manifest.json"
}
