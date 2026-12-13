#!/bin/sh
# platform: host-agnostic -- sh and awk only, for Linux and 10.9 alike
# json-check.sh < DOC: exits 0 when DOC is one JSON value (RFC 8259) and nothing else, printing one line per leaf in
# document order, PATH<TAB>TOKEN: PATH the keys and array indexes from the top joined by /, TOKEN the leaf as written
# (a string keeps its quotes and escapes), an empty object or array {} or []. Else exits 1, the line and why on
# stderr. Refused: a trailing comma, a key given twice in one object, a raw control character or an escape other than
# \" \\ \/ \b \f \n \r \t \uXXXX in a string, a number JSON does not spell, anything after the value. A token may not
# span lines (none can, a string holding no raw newline); bytes past ASCII pass unchecked.
LC_ALL=C; export LC_ALL
exec awk '
  function bad(why) { printf "json-check: line %d: %s\n", NR, why > "/dev/stderr"; failed = 1; exit 1 }
  function path(   i, s) { s = ""; for (i = 1; i <= d; i++) s = s (i > 1 ? "/" : "") comp[i]; return s }
  function leaf(tok) { print path() "\t" tok }
  function after() { if (d == 0) st = "END"; else st = "E" }
  function value_start() {
    if (st == "V0") st = "V"
    if (st != "V") bad("a value where " want[st] " belongs")
  }
  function strtok(   t, c, k, rest) {
    if (!match(line, /^"([^"\\]|\\.)*"/)) bad("an unterminated string")
    t = substr(line, 1, RLENGTH)
    for (c = 1; c <= 31; c++) if (index(t, ctl[c])) bad("a raw control character in a string")
    rest = t
    while ((k = index(rest, "\\")) > 0) {
      c = substr(rest, k + 1, 1)
      if (c == "u") {
        if (substr(rest, k + 2, 4) !~ /^[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]$/) bad("a bad \\u escape")
        rest = substr(rest, k + 6)
      } else if (index("\"\\/bfnrt", c)) rest = substr(rest, k + 2)
      else bad("a bad escape \\" c)
    }
    line = substr(line, RLENGTH + 1)
    return t
  }
  BEGIN {
    for (c = 1; c <= 31; c++) ctl[c] = sprintf("%c", c)
    st = "V"; d = 0
    want["V"] = "a value"; want["V0"] = "a value or ]"; want["K"] = "a key or }"; want["K2"] = "a key"
    want[":"] = "a colon"; want["E"] = "a comma or a close"; want["END"] = "nothing"
  }
  {
    line = $0
    for (;;) {
      sub(/^[ \t\r]+/, "", line)
      if (line == "") break
      c = substr(line, 1, 1)
      if (c == "\"") {
        if (st == "K" || st == "K2") {
          t = strtok()
          k = substr(t, 2, length(t) - 2)
          if ((oid[d] SUBSEP k) in seen) bad("the key " t " twice in one object")
          seen[oid[d] SUBSEP k] = 1
          comp[d] = k
          st = ":"
        } else { value_start(); leaf(strtok()); after() }
      } else if (c == "{" || c == "[") {
        value_start()
        line = substr(line, 2)
        d++
        kind[d] = c
        if (c == "{") { st = "K"; oid[d] = ++nobj }
        else { st = "V0"; idx[d] = 0; comp[d] = 0 }
      } else if (c == "}" || c == "]") {
        if (d == 0 || (c == "}") != (kind[d] == "{")) bad("a " c " closing nothing open")
        if (st == "K" || st == "V0") { d--; leaf(c == "}" ? "{}" : "[]"); d++ }
        else if (st != "E") bad("a " c " where " want[st] " belongs")
        line = substr(line, 2)
        d--
        after()
      } else if (c == ":") {
        if (st != ":") bad("a colon where " want[st] " belongs")
        line = substr(line, 2)
        st = "V"
      } else if (c == ",") {
        if (st != "E") bad("a comma where " want[st] " belongs")
        line = substr(line, 2)
        if (kind[d] == "{") st = "K2"
        else { idx[d]++; comp[d] = idx[d]; st = "V" }
      } else if (match(line, /^-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][-+]?[0-9]+)?/)) {
        value_start()
        t = substr(line, 1, RLENGTH)
        line = substr(line, RLENGTH + 1)
        if (line ~ /^[0-9A-Za-z.+-]/) bad("a number JSON does not spell")
        leaf(t)
        after()
      } else if (match(line, /^(true|false|null)/)) {
        value_start()
        t = substr(line, 1, RLENGTH)
        line = substr(line, RLENGTH + 1)
        if (line ~ /^[0-9A-Za-z_]/) bad("a word JSON does not know")
        leaf(t)
        after()
      } else bad("an unexpected " c)
    }
  }
  END { if (!failed && st != "END") { printf "json-check: at the end: %s expected\n", want[st] > "/dev/stderr"; exit 1 } }'
