# platform: macOS-only -- run by scripts/xcode-goldens.sh on the XML plutil writes; the reading is Foundation's
# usage: plutil -convert xml1 -o - FILE | python3 -I scripts/plist-canon.py > golden.plist.txt
#        One line per leaf, PATH<TAB>TYPE<TAB>VALUE. PATH is the /-joined keys and array indices from the root;
#        TYPE is string, data, empty-array or empty-dict; VALUE is the string, lowercase hex for data, empty for
#        the empty types. %, /, tab and newline in a key or string are %25, %2F, %09, %0A. Dictionary keys sort
#        by their UTF-8 bytes; arrays keep their order. Any other plist type is refused (exit 1): an ASCII
#        pbxproj holds none.
import plistlib
import sys


def esc(s):
    return s.replace("%", "%25").replace("/", "%2F").replace("\t", "%09").replace("\n", "%0A")


def walk(path, v, out):
    if isinstance(v, dict):
        if not v:
            out.append((path, "empty-dict", ""))
        for k in sorted(v, key=lambda k: k.encode("utf-8")):
            walk(path + [esc(k)], v[k], out)
    elif isinstance(v, list):
        if not v:
            out.append((path, "empty-array", ""))
        for i, e in enumerate(v):
            walk(path + [str(i)], e, out)
    elif isinstance(v, str):
        out.append((path, "string", esc(v)))
    elif isinstance(v, bytes):
        out.append((path, "data", v.hex()))
    else:
        sys.stderr.write("plist-canon: %s holds a %s, which an ASCII plist cannot\n" % ("/".join(path), type(v).__name__))
        sys.exit(1)


out = []
walk([], plistlib.load(sys.stdin.buffer), out)
w = sys.stdout.buffer
for path, kind, value in out:
    w.write(("%s\t%s\t%s\n" % ("/".join(path), kind, value)).encode("utf-8"))
